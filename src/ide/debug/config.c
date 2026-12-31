#ifdef __linux__
#define _GNU_SOURCE
#else
#define _DARWIN_C_SOURCE
#endif

#include "ide/debug/config.h"
#include "ide/config_file.h"
#include "ide/debug/js.h"
#include "platform/path.h"
#include "platform/program.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <yyjson.h>

enum {
    MAX_DEPTH = 4,
    MAX_FOLDERS = 600,
    MAX_ENTRIES = 20000,
    MAX_SOURCE = 64 * 1024,
    MAX_TARGETS = 32 * 1024 * 1024,
    MAX_NAMES = 512,
    /* Entries that one kind of project adds. */
    MAX_PROGRAMS = 8,
    MAX_BUILD_FOLDERS = 8,
};

struct list {
    wsap_dap_config *items;
    size_t count, capacity;
    wsap_dap_config unused;
    bool failed;
};

/* A file or folder that shows how to start something. */
enum marker_kind { DJANGO, PYTHON_SOURCE, CARGO, GO_SOURCE, MESON, CMAKE, MAKE, ZIG, SWIFT, JS_PACKAGE };

struct marker {
    enum marker_kind kind;
    size_t depth;
    time_t built; /* Last build in a build folder, otherwise 0. */
    char *path;
};

struct scan {
    struct marker *items;
    size_t count, capacity;
};

/* --- Files and paths --- */

static bool join(char out[PATH_MAX], const char *dir, const char *name)
{
    int n = snprintf(out, PATH_MAX, "%s/%s", dir, name);
    return n > 0 && n < PATH_MAX;
}

static bool regular_file(const char *path)
{
    struct stat st;
    return !stat(path, &st) && S_ISREG(st.st_mode);
}

static bool has_file(const char *dir, const char *name)
{
    char path[PATH_MAX];
    return join(path, dir, name) && regular_file(path);
}

/* Reads at most limit bytes. Returns an owned string, or NULL. */
static char *read_text(const char *path, size_t limit)
{
    if (!regular_file(path)) return NULL;
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    size_t size = 0, capacity = 8192;
    char *text = malloc(capacity);
    while (text && size < limit) {
        size_t avail = capacity - size - 1;
        size_t rem = limit - size;
        size_t got = fread(text + size, 1, avail < rem ? avail : rem, file);
        if (!got) break;
        size += got;
        if (size == limit || size + 1 < capacity) continue;
        if (capacity > SIZE_MAX / 2u) {
            free(text);
            text = NULL;
            break;
        }
        capacity *= 2u;
        char *next = realloc(text, capacity);
        if (!next) free(text);
        text = next;
    }
    fclose(file);
    if (text) text[size < limit ? size : limit] = '\0';
    return text;
}

static bool inside(const char *dir, const char *path)
{
    size_t length = strlen(dir);
    return path && !strncmp(dir, path, length) && (!path[length] || path[length] == '/');
}

/* Returns path relative to dir, or path itself if it is elsewhere. */
static const char *relative(const char *dir, const char *path)
{
    size_t length = strlen(dir);
    if (!inside(dir, path)) return path;
    return path[length] ? path + length + 1 : ".";
}

/* Removes the last part of path. Returns false at the top. */
static bool go_up(char *path)
{
    char *slash = strrchr(path, '/');
    if (!slash || slash == path || (wsap_drive_path(path) && slash == path + 2)) return false;
    *slash = '\0';
    return true;
}

static const char *file_name(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static bool has_suffix(const char *text, const char *suffix)
{
    size_t length = strlen(text), end = strlen(suffix);
    return length >= end && !strcmp(text + length - end, suffix);
}

static const char *next_line(const char *line)
{
    line += strcspn(line, "\n");
    return *line ? line + 1 : line;
}

/* Copies the identifier at text and returns its length, or 0 if there is none or it is too long. */
static size_t identifier(const char *text, char *out, size_t size)
{
    size_t n = 0;
    while (isalnum((unsigned char)text[n]) || text[n] == '_') n++;
    if (!n || n >= size || isdigit((unsigned char)*text)) return 0;
    memcpy(out, text, n);
    out[n] = '\0';
    return n;
}

/* --- Launch list --- */

static void set_text(struct list *list, char **field, const char *text)
{
    if (list->failed) return;
    free(*field);
    *field = strdup(text);
    if (!*field) list->failed = true;
}

static void add_to(struct list *list, char ***items, size_t *count, const char *text)
{
    if (list->failed) return;
    char **next = realloc(*items, (*count + 1) * sizeof(*next));
    if (next) *items = next;
    if (!next || !(next[*count] = strdup(text))) list->failed = true;
    else ++*count;
}

/* Appends a launch. Returns a placeholder without effect after an allocation failure. */
static wsap_dap_config *add(struct list *list, const char *adapter, const char *source, const char *cwd,
                            const char *format, ...)
{
    char label[512];
    va_list args;
    va_start(args, format);
    vsnprintf(label, sizeof(label), format, args);
    va_end(args);
    if (list->failed) return &list->unused;
    if (list->count == list->capacity) {
        size_t capacity = list->capacity ? list->capacity * 2 : 16;
        wsap_dap_config *next = realloc(list->items, capacity * sizeof(*next));
        if (!next) {
            list->failed = true;
            return &list->unused;
        }
        list->items = next;
        list->capacity = capacity;
    }
    wsap_dap_config *config = &list->items[list->count++];
    *config = (wsap_dap_config){0};
    set_text(list, &config->label, label);
    set_text(list, &config->adapter, adapter);
    set_text(list, &config->source, source);
    set_text(list, &config->request, "launch");
    set_text(list, &config->cwd, cwd);
    return config;
}

static void add_arg(struct list *list, wsap_dap_config *config, const char *text)
{
    add_to(list, &config->args, &config->arg_count, text);
}

static void add_build(struct list *list, wsap_dap_config *config, const char *const *command)
{
    for (; *command; command++) add_to(list, &config->build, &config->build_count, *command);
}

/* --- Search --- */

static time_t modified_at(const struct stat *st)
{
#ifdef __APPLE__
    return st->st_mtimespec.tv_sec;
#else
    return st->st_mtim.tv_sec;
#endif
}

static void add_marker(struct scan *scan, enum marker_kind kind, size_t depth, const char *path)
{
    if (scan->count == scan->capacity) {
        size_t capacity = scan->capacity ? scan->capacity * 2 : 32;
        struct marker *next = realloc(scan->items, capacity * sizeof(*next));
        if (!next) return;
        scan->items = next;
        scan->capacity = capacity;
    }
    struct stat st;
    char log[PATH_MAX];
    bool build = kind == MESON || kind == CMAKE;
    if (build && (!join(log, path, ".ninja_log") || stat(log, &st)) && stat(path, &st)) build = false;
    char *copy = strdup(path);
    if (copy) scan->items[scan->count++] = (struct marker){kind, depth, build ? modified_at(&st) : 0, copy};
}

static bool one_of(const char *name, const char *const *names)
{
    for (; *names; names++)
        if (!strcmp(name, *names)) return true;
    return false;
}

static int compare_names(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* Lists the visible entries of dir in alphabetical order. The caller frees each name. */
static size_t list_folder(const char *dir, char *names[], size_t capacity)
{
    size_t count = 0;
    DIR *stream = opendir(dir);
    struct dirent *entry;
    while (stream && count < capacity && (entry = readdir(stream)))
        if (*entry->d_name != '.' && (names[count] = strdup(entry->d_name))) count++;
    if (stream) closedir(stream);
    qsort(names, count, sizeof(*names), compare_names);
    return count;
}

static bool is_folder(const char *path, const struct dirent *entry)
{
#ifdef DT_DIR
    if (entry->d_type != DT_UNKNOWN) return entry->d_type == DT_DIR;
#else
    (void)entry;
#endif
    struct stat st;
#ifdef _WIN32
    return !stat(path, &st) && S_ISDIR(st.st_mode);
#else
    return !lstat(path, &st) && S_ISDIR(st.st_mode);
#endif
}

static int compare_markers(const void *a, const void *b)
{
    const struct marker *x = a, *y = b;
    if (x->built != y->built) return x->built > y->built ? -1 : 1;
    if (x->depth != y->depth) return x->depth < y->depth ? -1 : 1;
    return strcmp(x->path, y->path);
}

/* Lists the markers below root: build folders by age, then the others by depth. */
static void search(const char *root, struct scan *scan)
{
    static const char *const apps[] = {
        "main.py", "app.py", "api.py", "asgi.py", "wsgi.py", "server.py", "application.py", "__init__.py", NULL,
    };
    static const char *const skipped[] = {
        "node_modules", "__pycache__", "site-packages", "dist-packages", "third_party", "vendor", "subprojects",
        "CMakeFiles", NULL,
    };
    static const struct { const char *name; enum marker_kind kind; } markers[] = {
        {"manage.py", DJANGO}, {"Cargo.toml", CARGO}, {"main.go", GO_SOURCE}, {"CMakeCache.txt", CMAKE},
        {"Makefile", MAKE}, {"makefile", MAKE}, {"build.zig", ZIG}, {"Package.swift", SWIFT}, {"package.json", JS_PACKAGE},
    };
    struct { char *path; size_t depth; } *queue = calloc(MAX_FOLDERS, sizeof(*queue));
    size_t first = 0, last = 0, entries = 0;
    if (queue && (queue[0].path = strdup(root))) last = 1;
    while (first < last) {
        const char *dir = queue[first].path;
        size_t depth = queue[first].depth, children = last;
        bool generated = false;
        DIR *stream = opendir(dir);
        struct dirent *entry;
        while (stream && entries < MAX_ENTRIES && (entry = readdir(stream))) {
            const char *name = entry->d_name;
            char path[PATH_MAX];
            entries++;
            if (!strcmp(name, "CACHEDIR.TAG") || !strcmp(name, "pyvenv.cfg")) generated = true;
            if (*name == '.' || !join(path, dir, name)) continue;
            if (!strcmp(name, "meson-info")) {
                add_marker(scan, MESON, depth, dir);
                generated = true;
                continue;
            }
            bool known = false;
            for (size_t i = 0; i < sizeof(markers) / sizeof(*markers); i++) {
                if (strcmp(name, markers[i].name)) continue;
                known = true;
                bool folder = markers[i].kind != DJANGO && markers[i].kind != CARGO && markers[i].kind != GO_SOURCE &&
                              markers[i].kind != JS_PACKAGE;
                add_marker(scan, markers[i].kind, depth, folder ? dir : path);
                if (markers[i].kind == CMAKE) generated = true;
            }
            if (one_of(name, apps)) add_marker(scan, PYTHON_SOURCE, depth, path);
            else if (!known && depth < MAX_DEPTH && last < MAX_FOLDERS && !one_of(name, skipped) &&
                     is_folder(path, entry) && (queue[last].path = strdup(path))) queue[last++].depth = depth + 1;
        }
        if (stream) closedir(stream);
        /* Build output and environments contain nothing to start from source. */
        while (generated && last > children) free(queue[--last].path);
        free(queue[first++].path);
    }
    free(queue);
    if (scan->count) qsort(scan->items, scan->count, sizeof(*scan->items), compare_markers);
}

/* --- Python --- */

/* Finds the folder that commands for path run in: the closest one with a project file. */
static void python_project(const char *root, const char *path, char out[PATH_MAX])
{
    static const char *const files[] = {
        "pyproject.toml", "manage.py", "requirements.txt", "setup.py", "setup.cfg", "pytest.ini", "tox.ini", NULL,
    };
    snprintf(out, PATH_MAX, "%s", path);
    while (go_up(out) && inside(root, out)) {
        for (const char *const *file = files; *file; file++)
            if (has_file(out, *file)) return;
    }
    snprintf(out, PATH_MAX, "%s", root);
}

/* Writes the import name of the file path. A src folder is not part of it, and *source tells
 * whether Python has to search that folder. Returns false if the path is not importable. */
static bool module_name(const char *project, const char *path, char *out, size_t size, bool *source)
{
    const char *name = relative(project, path);
    *source = !strncmp(name, "src/", 4) && !has_file(project, "src/__init__.py");
    if (*source) name += 4;
    int n = snprintf(out, size, "%s", name);
    if (n <= 3 || (size_t)n >= size || !has_suffix(out, ".py")) return false;
    out[n - 3] = '\0';
    for (char *p = out; *p; p++) {
        if (*p == '/') *p = '.';
        else if (!isalnum((unsigned char)*p) && *p != '_' && !((unsigned char)*p & 0x80)) return false;
    }
    if (has_suffix(out, ".__init__")) out[strlen(out) - strlen(".__init__")] = '\0';
    return strcmp(out, "__init__") != 0;
}

/* Finds a line such as "app = FastAPI(" without indentation. Writes the name of the variable. */
static bool find_application(const char *text, const char *type, char *name, size_t size)
{
    for (const char *line = text; *line; line = next_line(line)) {
        size_t n = identifier(line, name, size);
        if (!n) continue;
        const char *p = line + n + strspn(line + n, " ");
        if (*p == ':') p += strcspn(p, "=\n");
        if (*p != '=') continue;
        p++;
        p += strspn(p, " (");
        const char *open = p + strcspn(p, "(\n");
        size_t length = strlen(type);
        if (*open != '(' || (size_t)(open - p) < length || strncmp(open - length, type, length)) continue;
        if (open - length == p || open[-(ptrdiff_t)length - 1] == '.') return true;
    }
    return false;
}

static void add_web_application(struct list *list, const char *root, const char *path, const char *text)
{
    char name[64], module[512], project[PATH_MAX], target[600];
    bool source;
    bool fastapi = find_application(text, "FastAPI", name, sizeof(name));
    bool flask = !fastapi && find_application(text, "Flask", name, sizeof(name));
    /* Flask finds and calls this function without its name. */
    bool factory = !fastapi && !flask && strstr(text, "flask") && strstr(text, "\ndef create_app(");
    if (!fastapi && !flask && !factory) return;
    python_project(root, path, project);
    if (!module_name(project, path, module, sizeof(module), &source)) return;
    for (size_t i = 0; i < list->count; i++) {
        const wsap_dap_config *other = &list->items[i];
        if (!strcmp(other->cwd, project) && strstr(other->label, module) &&
            (!strcmp(other->source, "FastAPI") || !strcmp(other->source, "Flask"))) return;
    }
    if (fastapi) {
        snprintf(target, sizeof(target), "%s:%s", module, name);
        wsap_dap_config *config = add(list, "Debugpy", "FastAPI", project, "uvicorn %s", target);
        set_text(list, &config->options, "{\"module\":\"uvicorn\"}");
        add_arg(list, config, target);
        add_arg(list, config, "--reload");
        if (source) {
            add_arg(list, config, "--app-dir");
            add_arg(list, config, "src");
        }
        return;
    }
    snprintf(target, sizeof(target), "%s%s%s", source ? relative(project, path) : module, flask ? ":" : "",
             flask ? name : "");
    wsap_dap_config *config = add(list, "Debugpy", "Flask", project, "flask --app %s run", target);
    set_text(list, &config->options, "{\"module\":\"flask\",\"jinja\":true}");
    add_arg(list, config, "--app");
    add_arg(list, config, target);
    add_arg(list, config, "run");
    add_arg(list, config, "--debug");
}

/* Writes the part of a pytest node ID after the file, such as "TestApi::test_get". Follows the
 * indentation down to line. Returns false if the line is outside of a test. */
static bool python_test_at(const char *text, uint32_t line, char *out, size_t size)
{
    struct { size_t indent; bool function; char name[128]; } scopes[8];
    size_t depth = 0;
    bool quoted = false, decorator = false, past = false;
    const char *p = text;
    for (uint32_t i = 0; *p; p = next_line(p)) {
        size_t indent = strspn(p, " \t"), length = strcspn(p, "\n");
        const char *code = p + indent;
        bool skip = quoted || strchr("\r\n#)]}", *code);
        for (size_t k = 0; k + 2 < length; k++) {
            if (strncmp(p + k, "\"\"\"", 3) && strncmp(p + k, "'''", 3)) continue;
            quoted = !quoted;
            k += 2;
        }
        if (i == line) past = true;
        if (!skip) {
            while (depth && scopes[depth - 1].indent >= indent) depth--;
            /* A decorator belongs to the definition below it. */
            decorator = *code == '@';
            if (!strncmp(code, "async ", 6)) code += 6;
            bool function = !strncmp(code, "def ", 4);
            if (function || !strncmp(code, "class ", 6)) {
                if (depth == sizeof(scopes) / sizeof(*scopes)) break;
                code += function ? 4 : 6;
                if (identifier(code, scopes[depth].name, sizeof(scopes[depth].name))) {
                    scopes[depth].indent = indent;
                    scopes[depth++].function = function;
                }
            }
        }
        if (past && !decorator) break;
        if (!past) i++;
    }
    size_t used = 0;
    for (size_t i = 0; i < depth; i++) {
        int n = snprintf(out + used, size - used, "%s%s", i ? "::" : "", scopes[i].name);
        if (n < 0 || (size_t)n >= size - used) return false;
        used += (size_t)n;
        if (scopes[i].function) return !strncmp(scopes[i].name, "test", 4);
    }
    return false;
}

static void add_pytest(struct list *list, const char *root, const char *project, const char *target)
{
    char path[PATH_MAX];
    const char *folder = relative(root, project);
    snprintf(path, sizeof(path), "%s%s%s", strcmp(folder, ".") ? folder : "", strcmp(folder, ".") ? "/" : "", target);
    wsap_dap_config *config = add(list, "Debugpy", "pytest", project, *path ? "pytest %s" : "pytest%s", path);
    set_text(list, &config->options, "{\"module\":\"pytest\"}");
    if (*target) add_arg(list, config, target);
}

static void suggest_python(struct list *list, const struct wsap_debug_context *context, const struct scan *scan)
{
    char project[PATH_MAX], module[512], target[PATH_MAX + 512];
    const char *file = context->lang == WSAP_LANG_PYTHON ? context->file : NULL;
    const char *name = file ? file_name(file) : "";
    bool test = file && (!strncmp(name, "test_", 5) || has_suffix(name, "_test.py"));
    bool source;
    if (file) python_project(context->root, file, project);
    if (test) {
        char node[512];
        if (context->text && python_test_at(context->text, context->line, node, sizeof(node))) {
            snprintf(target, sizeof(target), "%s::%s", relative(project, file), node);
            add_pytest(list, context->root, project, target);
        }
        add_pytest(list, context->root, project, relative(project, file));
    }
    if (file && !test && context->text) add_web_application(list, context->root, file, context->text);
    size_t count = 0;
    for (size_t i = 0; i < scan->count && count < MAX_PROGRAMS; i++) {
        const struct marker *marker = &scan->items[i];
        size_t before = list->count;
        if (marker->kind == PYTHON_SOURCE) {
            char *text = read_text(marker->path, MAX_SOURCE);
            if (text) add_web_application(list, context->root, marker->path, text);
            free(text);
        } else if (marker->kind == DJANGO) {
            char dir[PATH_MAX];
            snprintf(dir, sizeof(dir), "%s", marker->path);
            go_up(dir);
            wsap_dap_config *config = add(list, "Debugpy", "Django", dir, "%s runserver",
                                          relative(context->root, marker->path));
            set_text(list, &config->program, marker->path);
            set_text(list, &config->options, "{\"django\":true}");
            add_arg(list, config, "runserver");
        }
        count += list->count - before;
    }
    if (file && !test && strcmp(name, "__init__.py")) {
        const char *path = relative(context->root, file);
        wsap_dap_config *config = add(list, "Debugpy", "Python", project, "python %s", path);
        set_text(list, &config->program, file);
        char dir[PATH_MAX];
        snprintf(dir, sizeof(dir), "%s", file);
        go_up(dir);
        if (has_file(dir, "__init__.py") && module_name(project, file, module, sizeof(module), &source) && !source) {
            if (has_suffix(module, ".__main__")) module[strlen(module) - strlen(".__main__")] = '\0';
            config = add(list, "Debugpy", "Python", project, "python -m %s", module);
            snprintf(target, sizeof(target), "{\"module\":\"%s\"}", module);
            set_text(list, &config->options, target);
        }
    }
    if (!context->project) return;
    if (!file) snprintf(project, sizeof(project), "%s", context->root);
    static const char *const suites[] = {
        "conftest.py", "pytest.ini", "tests/conftest.py", "tests/__init__.py", "test/conftest.py", NULL,
    };
    for (const char *const *suite = suites; *suite; suite++) {
        if (!has_file(project, *suite)) continue;
        add_pytest(list, context->root, project, "");
        break;
    }
}

/* --- JavaScript and TypeScript --- */

/* A package.json file with its folder. */
struct package {
    char dir[PATH_MAX];
    yyjson_doc *doc;
    yyjson_val *scripts;
};

static yyjson_doc *read_json(const char *path)
{
    char *text = read_text(path, MAX_SOURCE * 16);
    yyjson_doc *doc = text ? yyjson_read(text, strlen(text), 0) : NULL;
    free(text);
    return doc;
}

/* Reads the closest package.json above path. Without one, commands run in root. */
static struct package open_package(const char *root, const char *path)
{
    struct package package = {0};
    char file[PATH_MAX];
    snprintf(package.dir, sizeof(package.dir), "%s", path);
    while (go_up(package.dir) && inside(root, package.dir)) {
        if (!has_file(package.dir, "package.json")) continue;
        package.doc = join(file, package.dir, "package.json") ? read_json(file) : NULL;
        package.scripts = yyjson_obj_get(yyjson_doc_get_root(package.doc), "scripts");
        return package;
    }
    snprintf(package.dir, sizeof(package.dir), "%s", root);
    return package;
}

/* Finds a file of an installed package as Node.js does: in node_modules beside dir and above. */
static bool find_module(const char *dir, const char *name, char out[PATH_MAX])
{
    char folder[PATH_MAX], relative_path[PATH_MAX];
    snprintf(folder, sizeof(folder), "%s", dir);
    if (!join(relative_path, "node_modules", name)) return false;
    do {
        if (has_file(folder, relative_path)) return join(out, folder, relative_path);
    } while (go_up(folder));
    return false;
}

/* Returns true if dir or a folder between it and root contains one of the files. */
static bool project_has(const char *root, const char *dir, const char *const *files)
{
    char folder[PATH_MAX];
    snprintf(folder, sizeof(folder), "%s", dir);
    do {
        for (const char *const *file = files; *file; file++)
            if (has_file(folder, *file)) return true;
    } while (go_up(folder) && inside(root, folder));
    return false;
}

static bool depends_on(const struct package *package, const char *name)
{
    yyjson_val *root = yyjson_doc_get_root(package->doc);
    return yyjson_obj_get(yyjson_obj_get(root, "dependencies"), name) ||
           yyjson_obj_get(yyjson_obj_get(root, "devDependencies"), name);
}

static const char *package_manager(const char *root, const struct package *package)
{
    static const struct { const char *name; const char *files[3]; } managers[] = {
        {"pnpm", {"pnpm-lock.yaml"}}, {"yarn", {"yarn.lock"}}, {"bun", {"bun.lock", "bun.lockb"}},
        {"npm", {"package-lock.json"}},
    };
    const char *chosen = yyjson_get_str(yyjson_obj_get(yyjson_doc_get_root(package->doc), "packageManager"));
    for (size_t i = 0; chosen && i < sizeof(managers) / sizeof(*managers); i++) {
        size_t length = strlen(managers[i].name);
        if (!strncmp(chosen, managers[i].name, length) && (!chosen[length] || chosen[length] == '@'))
            return managers[i].name;
    }
    for (size_t i = 0; i < sizeof(managers) / sizeof(*managers); i++)
        if (project_has(root, package->dir, managers[i].files)) return managers[i].name;
    return "npm";
}

/* Adds a launch for js-debug. text is a JSON object of options, or NULL for a Node.js program. */
static wsap_dap_config *add_js(struct list *list, const char *source, const char *dir, const char *text,
                               const char *label)
{
    wsap_dap_config *config = add(list, "JavaScript", source, dir, "%s", label);
    set_text(list, &config->options, text ? text : "{\"type\":\"pwa-node\"}");
    return config;
}

/* A test or a group of tests with the names around it, such as "math adds". */
struct js_test {
    char label[512];
    char pattern[1024]; /* Regular expressions for the names, separated by line breaks. */
    uint32_t line;      /* Zero-based. */
    bool suite;
};

/* Returns the end of a placeholder such as %s, $name, or ${value} at i, or i if there is none.
 * Table tests and templates replace them when the test runs. */
static size_t placeholder_end(const char *text, size_t length, size_t i, char quote)
{
    size_t end = i + 1;
    if (text[i] == '%') return end < length && strchr("sdifjoOpc#$%", text[end]) ? end + 1 : i;
    if (text[i] != '$' || end >= length) return i;
    if (quote == '`' && text[end] == '{') {
        while (end < length && text[end] != '}') end++;
        return end < length ? end + 1 : end;
    }
    if (!isalpha((unsigned char)text[end]) && text[end] != '#') return i;
    while (end < length && (isalnum((unsigned char)text[end]) || strchr("_.#", text[end]))) end++;
    return end;
}

/* Appends the name of one call to test. Returns false if it does not fit. */
static bool add_test_name(struct js_test *test, const char *text, size_t length, char quote)
{
    static const char mark[] = "…";
    size_t label = strlen(test->label), pattern = strlen(test->pattern);
    if (label + length * (sizeof(mark) - 1) + 2 > sizeof(test->label) ||
        pattern + 2 * length + 2 > sizeof(test->pattern)) return false;
    if (label) {
        test->label[label++] = ' ';
        test->pattern[pattern++] = '\n';
    }
    for (size_t i = 0; i < length;) {
        size_t end = placeholder_end(text, length, i, quote);
        if (end > i) {
            memcpy(test->label + label, mark, sizeof(mark) - 1);
            memcpy(test->pattern + pattern, ".*", 2);
            label += sizeof(mark) - 1;
            pattern += 2;
            i = end;
            continue;
        }
        if (text[i] == '\\' && i + 1 < length) i++;
        if (strchr("\\^$.*+?()[]{}|/", text[i])) test->pattern[pattern++] = '\\';
        test->label[label++] = test->pattern[pattern++] = text[i++];
    }
    test->label[label] = test->pattern[pattern] = '\0';
    return true;
}

/* Skips a string, a template, a comment, or a regular expression at p. previous is the last
 * character of code before it. Returns p if none of these starts there. */
static const char *skip_literal(const char *p, char previous)
{
    if (*p == '/' && p[1] == '/') return p + strcspn(p, "\n");
    if (*p == '/' && p[1] == '*') {
        const char *end = strstr(p + 2, "*/");
        return end ? end + 2 : p + strlen(p);
    }
    bool expression = *p == '/' && (!previous || strchr("(,=:[!&|?{};+", previous));
    if (!strchr("\"'`", *p) && !expression) return p;
    char quote = *p;
    bool set = false;
    const char *q = p + 1;
    for (; *q && (*q != quote || set); q++) {
        if (*q == '\\' && q[1]) q++;
        else if (*q == '\n' && quote != '`') return expression ? p : q;
        else if (expression && (*q == '[' || *q == ']')) set = *q == '[';
    }
    return *q ? q + 1 : q;
}

static bool word_character(char c)
{
    return isalnum((unsigned char)c) || c == '_' || c == '$';
}

/* Skips the parentheses that start at p with everything between them. */
static const char *skip_parentheses(const char *p)
{
    int depth = 0;
    char previous = 0;
    do {
        const char *next = skip_literal(p, previous);
        if (next != p) {
            if (*p != '/' || (p[1] != '/' && p[1] != '*')) previous = '"';
            p = next;
            continue;
        }
        depth += (*p == '(') - (*p == ')');
        if (!isspace((unsigned char)*p)) previous = *p;
        p++;
    } while (*p && depth);
    return p;
}

/* Reads the start of a call such as describe("name", it.each(table)("name", or test.only(`name`,
 * at p. Returns its opening parenthesis, or NULL. */
static const char *test_call(const char *p, bool *suite)
{
    static const char *const names[] = {"describe", "suite", "context", "it", "test", "specify"};
    /* Playwright adds its hooks and steps to the function test. */
    static const char *const others[] = {"beforeAll", "beforeEach", "afterAll", "afterEach", "use", "step", "extend", NULL};
    char word[32];
    size_t length = identifier(p, word, sizeof(word)), i = 0;
    while (i < sizeof(names) / sizeof(*names) && strcmp(word, names[i])) i++;
    if (!length || i == sizeof(names) / sizeof(*names)) return NULL;
    *suite = i < 3;
    p += length;
    while (*p == '.' && (length = identifier(p + 1, word, sizeof(word)))) {
        if (one_of(word, others)) return NULL;
        if (!strcmp(word, "describe")) *suite = true;
        p += length + 1;
        if (strcmp(word, "each") && strcmp(word, "for") && strcmp(word, "skipIf") && strcmp(word, "runIf")) continue;
        p += strspn(p, " \t\r\n");
        p = *p == '`' ? skip_literal(p, '(') : *p == '(' ? skip_parentheses(p) : p;
    }
    p += strspn(p, " \t\r\n");
    return *p == '(' ? p : NULL;
}

/* Finds the innermost test or group of tests that contains line. */
static bool js_test_at(const char *text, uint32_t line, struct js_test *test)
{
    struct { const char *start, *name; size_t length; int depth; bool suite; } calls[16];
    size_t count = 0;
    const char *target = text;
    for (uint32_t i = 0; i < line && *target; i++) target = next_line(target);
    const char *end = target + strcspn(target, "\n");
    int depth = 0;
    char previous = 0;
    bool found = false;
    for (const char *p = text; *p && !found && (p <= end || (count && calls[0].start <= end));) {
        const char *next = skip_literal(p, previous);
        if (next != p) {
            if (*p != '/' || (p[1] != '/' && p[1] != '*')) previous = '"';
            p = next;
            continue;
        }
        bool suite, word = word_character(*p) && (p == text || !word_character(p[-1]));
        const char *open = word && previous != '.' ? test_call(p, &suite) : NULL;
        if (open) {
            const char *name = open + 1 + strspn(open + 1, " \t\r\n"), *after = skip_literal(name, '(');
            if (strchr("\"'`", *name) && after > name + 1 && after[-1] == *name &&
                count < sizeof(calls) / sizeof(*calls)) {
                calls[count].start = p;
                calls[count].name = name;
                calls[count].length = (size_t)(after - name) - 2;
                calls[count].depth = depth;
                calls[count++].suite = suite;
            }
            depth++;
            p = open + 1;
            previous = '(';
            continue;
        }
        if (*p == '(') depth++;
        if (*p == ')') depth--;
        /* An inner call ends first, so the first one that covers the line is the innermost. */
        if (*p == ')' && count && calls[count - 1].depth >= depth) {
            found = p >= target && calls[count - 1].start <= end;
            if (!found) count--;
        }
        if (!isspace((unsigned char)*p)) previous = *p;
        p++;
    }
    /* Unfinished code can lack the end of a call. */
    while (!found && count && calls[count - 1].start > end) count--;
    if (!count) return false;
    *test = (struct js_test){.suite = calls[count - 1].suite};
    for (size_t i = 0; i < count; i++)
        if (!add_test_name(test, calls[i].name + 1, calls[i].length, *calls[i].name)) return false;
    for (const char *p = text; p < calls[count - 1].start; p++) test->line += *p == '\n';
    return true;
}

enum js_runner { NO_RUNNER, NODE_TEST, VITEST, JEST, MOCHA, PLAYWRIGHT };

/* Finds the program that runs the tests of file: the one that the file imports, or else the one
 * that the package installed. Writes the path of its script. */
static enum js_runner js_test_runner(const struct package *package, const char *text, char script[PATH_MAX])
{
    static const struct { enum js_runner runner; const char *import, *name, *file; } runners[] = {
        {PLAYWRIGHT, "@playwright/test", "playwright", "@playwright/test/cli.js"},
        {VITEST, "vitest", "vitest", "vitest/vitest.mjs"},
        {JEST, "@jest/globals", "jest", "jest/bin/jest.js"},
        {MOCHA, "mocha", "mocha", "mocha/bin/mocha.js"},
    };
    enum { COUNT = sizeof(runners) / sizeof(*runners) };
    char quoted[64];
    if (strstr(text, "'node:test'") || strstr(text, "\"node:test\"")) return NODE_TEST;
    for (size_t i = 0; i < COUNT; i++) {
        snprintf(quoted, sizeof(quoted), "%s\"", runners[i].import);
        bool imported = strstr(text, quoted) != NULL;
        quoted[strlen(quoted) - 1] = '\'';
        if ((imported || strstr(text, quoted)) && find_module(package->dir, runners[i].file, script)) return runners[i].runner;
    }
    /* Playwright needs its import. The others also work with global functions. */
    const char *command = yyjson_get_str(yyjson_obj_get(package->scripts, "test"));
    for (size_t i = 1; command && i < COUNT; i++)
        if (strstr(command, runners[i].name) && find_module(package->dir, runners[i].file, script)) return runners[i].runner;
    for (size_t i = 1; i < COUNT; i++)
        if (find_module(package->dir, runners[i].file, script)) return runners[i].runner;
    return NO_RUNNER;
}

/* What Node.js needs to run a source file. */
struct js_loader {
    const char *name;
    const char *args[3];
};

/* Node.js 22.18 and later run TypeScript on their own, except for JSX and some syntax. */
static struct js_loader js_loader(const struct package *package, const char *file)
{
    char path[PATH_MAX];
    bool typed = has_suffix(file, "ts") || has_suffix(file, ".tsx") || has_suffix(file, ".jsx");
    if (typed && find_module(package->dir, "tsx/package.json", path))
        return (struct js_loader){"tsx", {"--import", "tsx"}};
    if (typed && find_module(package->dir, "ts-node/package.json", path)) {
        bool module = yyjson_equals_str(yyjson_obj_get(yyjson_doc_get_root(package->doc), "type"), "module");
        return module ? (struct js_loader){"ts-node", {"--loader", "ts-node/esm"}}
                      : (struct js_loader){"ts-node", {"--require", "ts-node/register"}};
    }
    return (struct js_loader){.name = "node"};
}

/* Returns the options for a launch in Node.js as an owned JSON object. pattern selects tests by
 * their name and can be NULL. */
static char *node_options(const struct js_loader *loader, const char *pattern)
{
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *object = yyjson_mut_obj(doc), *args = yyjson_mut_arr(doc);
    char text[sizeof(((struct js_test *)0)->pattern) + 512];
    yyjson_mut_doc_set_root(doc, object);
    yyjson_mut_obj_add_str(doc, object, "type", "pwa-node");
    for (const char *const *arg = loader->args; *arg; arg++) yyjson_mut_arr_add_str(doc, args, *arg);
    if (pattern) {
        snprintf(text, sizeof(text), "--test-name-pattern=%s", pattern);
        yyjson_mut_arr_add_str(doc, args, text);
    }
    if (yyjson_mut_arr_size(args)) yyjson_mut_obj_add_val(doc, object, "runtimeArgs", args);
    char *json = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    return json;
}

/* Adds the launch of a source file or of its tests with Node.js itself. */
static void add_node(struct list *list, const struct package *package, const char *file, const char *label,
                     const char *pattern)
{
    struct js_loader loader = js_loader(package, file);
    char *options = node_options(&loader, pattern);
    set_text(list, &add_js(list, "Node.js", package->dir, options, label)->program, file);
    free(options);
}

/* Writes a regular expression for the full name of test, which starts with the names of its
 * groups. Newer versions of Vitest separate them with " > " instead of spaces. */
static void full_pattern(const struct js_test *test, enum js_runner runner, char *out, size_t size)
{
    if (!size) return;
    const char *separator = runner == VITEST ? "( > | )" : " ";
    int start = snprintf(out, size, runner == VITEST ? "^ ?" : "^");
    if (start < 0 || (size_t)start >= size) return;
    size_t length = (size_t)start;
    for (const char *p = test->pattern; *p; p++) {
        int n = *p == '\n' ? snprintf(out + length, size - length, "%s", separator)
                           : snprintf(out + length, size - length, "%c", *p);
        if (n < 0 || (size_t)n >= size - length) return;
        length += (size_t)n;
    }
    snprintf(out + length, size - length, "%s", test->suite ? "( |$)" : "$");
}

/* Adds the launch of all tests in the active file, or of one test or group if it is not NULL. */
static void add_js_test(struct list *list, const struct wsap_debug_context *context, const struct package *package,
                        enum js_runner runner, const char *script, const struct js_test *test)
{
    static const char *const commands[] = {"", "node --test", "vitest", "jest", "mocha", "playwright test"};
    static const char *const sources[] = {"", "", "Vitest", "Jest", "Mocha", "Playwright"};
    /* A pause must not end a test, and one process is enough for one file. */
    static const char *const fixed[][5] = {
        [VITEST] = {"run", "--testTimeout=0", "--hookTimeout=0"},
        [JEST] = {"--runInBand", "--testTimeout=86400000", "--runTestsByPath"},
        [MOCHA] = {"--timeout=0"},
        [PLAYWRIGHT] = {"test", "--workers=1", "--timeout=0"},
    };
    char label[PATH_MAX + 600], pattern[sizeof(test->pattern) + 256];
    const char *path = relative(package->dir, context->file);
    snprintf(label, sizeof(label), "%s %s%s%s", commands[runner], relative(context->root, context->file),
             test ? ": " : "", test ? test->label : "");
    if (test) full_pattern(test, runner, pattern, sizeof(pattern));
    if (runner == NODE_TEST) {
        add_node(list, package, context->file, label, test ? pattern : NULL);
        return;
    }
    wsap_dap_config *config = add_js(list, sources[runner], package->dir, NULL, label);
    set_text(list, &config->program, script);
    for (const char *const *arg = fixed[runner]; *arg; arg++) add_arg(list, config, *arg);
    if (runner == PLAYWRIGHT && test) {
        snprintf(label, sizeof(label), "%s:%u", path, test->line + 1);
        path = label;
    }
    add_arg(list, config, path);
    if (!test || runner == PLAYWRIGHT) return;
    add_arg(list, config, runner == MOCHA ? "--grep" : "-t");
    add_arg(list, config, pattern);
}

static bool js_test_file(const char *path, const char *text)
{
    const char *name = file_name(path);
    return strstr(name, ".test.") || strstr(name, ".spec.") || strstr(path, "/__tests__/") ||
           strstr(text, "'node:test'") || strstr(text, "\"node:test\"") ||
           ((strstr(path, "/test/") || strstr(path, "/tests/")) && (strstr(text, "describe(") || strstr(text, "test(")));
}

static void suggest_js_file(struct list *list, const struct wsap_debug_context *context)
{
    static const char *const deno_files[] = {"deno.json", "deno.jsonc", "deno.lock", NULL};
    const char *file = context->file, *text = context->text ? context->text : "";
    struct package package = open_package(context->root, file);
    char script[PATH_MAX], options[256], label[PATH_MAX + 32];
    if (has_suffix(file, ".d.ts")) {
        yyjson_doc_free(package.doc);
        return;
    }
    bool deno = project_has(context->root, package.dir, deno_files) && !package.doc;
    if (deno) {
        bool test = strstr(text, "Deno.test") != NULL;
        snprintf(label, sizeof(label), "deno %s %s", test ? "test" : "run", relative(context->root, file));
        snprintf(options, sizeof(options), "{\"type\":\"pwa-node\",\"runtimeExecutable\":\"deno\",\"runtimeArgs\":"
                 "[\"%s\",\"--allow-all\"]}", test ? "test" : "run");
        set_text(list, &add_js(list, "Deno", package.dir, options, label)->program, file);
        yyjson_doc_free(package.doc);
        return;
    }
    if (js_test_file(file, text)) {
        enum js_runner runner = js_test_runner(&package, text, script);
        struct js_test test;
        if (runner && js_test_at(text, context->line, &test))
            add_js_test(list, context, &package, runner, script, &test);
        if (runner) add_js_test(list, context, &package, runner, script, NULL);
    } else {
        struct js_loader loader = js_loader(&package, file);
        snprintf(label, sizeof(label), "%s %s", loader.name, relative(context->root, file));
        /* Node.js cannot run JSX on its own. */
        if ((!has_suffix(file, ".tsx") && !has_suffix(file, ".jsx")) || *loader.args)
            add_node(list, &package, file, label, NULL);
    }
    yyjson_doc_free(package.doc);
}

/* Returns the order of a script in the list, or -1 to leave it out. */
static int script_rank(yyjson_val *scripts, const char *name, const char *command)
{
    static const char *const first[] = {"dev", "start", "serve", "server", "test", "e2e"};
    static const char *const hooks[] = {"prepare", "install", "preinstall", "postinstall", "prepack", "postpack",
                                        "prepublishOnly", NULL};
    /* js-debug cannot debug Bun, and the other tools do not run the program. */
    static const char *const others[] = {"bun", "deno", "eslint", "prettier", "biome", "stylelint", "oxlint", "tsc",
                                         "rm", "rimraf", "husky", "lint-staged", "echo", NULL};
    char word[32];
    size_t length = strcspn(command, " ");
    if (one_of(name, hooks) || !length) return -1;
    if (!strncmp(name, "pre", 3) && yyjson_obj_get(scripts, name + 3)) return -1;
    if (!strncmp(name, "post", 4) && yyjson_obj_get(scripts, name + 4)) return -1;
    snprintf(word, sizeof(word), "%.*s", (int)(length < sizeof(word) ? length : sizeof(word) - 1), command);
    if (one_of(word, others)) return -1;
    enum { COUNT = sizeof(first) / sizeof(*first) };
    for (int i = 0; i < COUNT; i++)
        if (!strcmp(name, first[i])) return i;
    return COUNT;
}

/* Reads the number after an option such as --port in the scripts that start a web server. */
static int script_port(yyjson_val *scripts)
{
    static const char *const names[] = {"dev", "start", "serve"}, *const flags[] = {"--port", " -p"};
    for (size_t i = 0; i < 3; i++) {
        const char *command = yyjson_get_str(yyjson_obj_get(scripts, names[i]));
        for (size_t j = 0; command && j < 2; j++) {
            const char *at = strstr(command, flags[j]);
            if (!at) continue;
            const char *num = at + strlen(flags[j]);
            num += strspn(num, " =");
            char *end = NULL;
            errno = 0;
            long port = strtol(num, &end, 10);
            if (end != num && errno == 0 && port > 0 && port <= UINT16_MAX) return (int)port;
        }
    }
    return 0;
}

static void add_package(struct list *list, const char *root, const char *path, size_t limit)
{
    static const struct { const char *name; int port; } servers[] = {
        {"next", 3000}, {"nuxt", 3000}, {"react-scripts", 3000}, {"astro", 4321}, {"@angular/cli", 4200}, {"vite", 5173},
    };
    struct package package = open_package(root, path);
    const char *manager = package_manager(root, &package), *folder = relative(root, package.dir);
    char label[PATH_MAX + 256];
    bool top = !strcmp(folder, ".");
    size_t i, n;
    yyjson_val *key, *value;
    if (yyjson_is_obj(package.scripts)) {
        for (int rank = 0; rank < 7; rank++) {
            yyjson_obj_foreach(package.scripts, i, n, key, value) {
                const char *name = yyjson_get_str(key), *command = yyjson_get_str(value);
                if (!name || !command || list->count >= limit || script_rank(package.scripts, name, command) != rank) continue;
                snprintf(label, sizeof(label), "%s run %s%s%s%s", manager, name, top ? "" : " (", top ? "" : folder, top ? "" : ")");
                wsap_dap_config *config = add_js(list, manager, package.dir, NULL, label);
                set_text(list, &config->program, manager);
                add_arg(list, config, "run");
                add_arg(list, config, name);
            }
        }
    }
    for (i = 0; i < sizeof(servers) / sizeof(*servers) && list->count < limit; i++) {
        if (!depends_on(&package, servers[i].name)) continue;
        char options[128];
        int port = script_port(package.scripts);
        snprintf(options, sizeof(options), "{\"type\":\"pwa-chrome\",\"url\":\"http://localhost:%d\"}",
                 port ? port : servers[i].port);
        snprintf(label, sizeof(label), "Chrome on localhost:%d%s%s%s", port ? port : servers[i].port, top ? "" : " (",
                 top ? "" : folder, top ? "" : ")");
        add_js(list, "Chrome", package.dir, options, label);
        break;
    }
    yyjson_doc_free(package.doc);
}

static void suggest_js(struct list *list, const struct wsap_debug_context *context, const struct scan *scan)
{
    bool active = context->file && (context->lang == WSAP_LANG_JS || context->lang == WSAP_LANG_TS);
    if (active) suggest_js_file(list, context);
    size_t limit = list->count + 2 * MAX_PROGRAMS;
    /* The package of the active file comes first. */
    char own[PATH_MAX] = "";
    if (context->file) {
        struct package package = open_package(context->root, context->file);
        if (package.doc && !join(own, package.dir, "package.json")) *own = '\0';
        yyjson_doc_free(package.doc);
    }
    if (*own && context->project) add_package(list, context->root, own, list->count + MAX_PROGRAMS);
    for (size_t i = 0; i < scan->count && list->count < limit; i++) {
        if (scan->items[i].kind != JS_PACKAGE || !strcmp(scan->items[i].path, own)) continue;
        size_t most = list->count + MAX_PROGRAMS;
        add_package(list, context->root, scan->items[i].path, most < limit ? most : limit);
    }
}

/* --- Compiled languages --- */

static bool contains_program(const struct list *list, const char *path)
{
    for (size_t i = 0; i < list->count; i++)
        if (list->items[i].program && !strcmp(list->items[i].program, path)) return true;
    return false;
}

static wsap_dap_config *add_program(struct list *list, const char *root, const char *source, const char *path,
                                    const char *const *build)
{
    wsap_dap_config *config = add(list, "CodeLLDB", source, root, "%s", relative(root, path));
    set_text(list, &config->program, path);
    add_build(list, config, build);
    return config;
}

/* Returns true for a native program. Scripts, objects, and shared libraries do not qualify. */
static bool native_program(const char *path)
{
    const char *name = file_name(path);
#ifdef _WIN32
    return has_suffix(name, ".exe") && regular_file(path);
#else
    unsigned char head[16] = {0};
    if (strstr(name, ".so") || has_suffix(name, ".dylib") || has_suffix(name, ".o") || !wsap_program_file(path))
        return false;
    FILE *file = fopen(path, "rb");
    if (!file) return false;
    size_t size = fread(head, 1, sizeof(head), file);
    fclose(file);
    if (size < sizeof(head)) return false;
    /* A Mach-O file states its type in the fourth word. 2 is a program. */
    return !memcmp(head, "\177ELF", 4) || !memcmp(head, "\xca\xfe\xba\xbe", 4) ||
           (!memcmp(head, "\xcf\xfa\xed\xfe", 4) && head[12] == 2);
#endif
}

/* Adds the programs in dir and in folders up to depth levels below it. */
static void add_programs(struct list *list, const char *root, const char *source, const char *dir,
                         size_t depth, size_t limit, const char *const *build)
{
    static const char *const skipped[] = {"CMakeFiles", "_deps", "Testing", "meson-info", "meson-private", NULL};
    char *names[MAX_NAMES], path[PATH_MAX];
    size_t count = list_folder(dir, names, MAX_NAMES);
    for (size_t i = 0; i < count && list->count < limit; i++)
        if (join(path, dir, names[i]) && native_program(path) && !contains_program(list, path))
            add_program(list, root, source, path, build);
    for (size_t i = 0; i < count; i++) {
        struct stat st;
        if (depth && list->count < limit && !one_of(names[i], skipped) && join(path, dir, names[i]) &&
            !stat(path, &st) && S_ISDIR(st.st_mode))
            add_programs(list, root, source, path, depth - 1, limit, build);
        free(names[i]);
    }
}

static bool builds_file(yyjson_val *target, const char *path)
{
    size_t i, j, groups, files;
    yyjson_val *group, *file;
    yyjson_val *target_sources = yyjson_obj_get(target, "target_sources");
    if (!path || !yyjson_is_arr(target_sources)) return false;
    yyjson_arr_foreach(target_sources, i, groups, group) {
        yyjson_val *sources = yyjson_obj_get(group, "sources");
        if (!yyjson_is_arr(sources)) continue;
        yyjson_arr_foreach(sources, j, files, file)
            if (yyjson_equals_str(file, path)) return true;
    }
    return false;
}

/* Reports whether Meson compiles dir with debug symbols. */
static bool meson_has_symbols(const char *dir)
{
    char path[PATH_MAX];
    char *text = join(path, dir, "meson-info/intro-buildoptions.json") ? read_text(path, MAX_TARGETS) : NULL;
    yyjson_doc *doc = text ? yyjson_read(text, strlen(text), 0) : NULL;
    yyjson_val *root = yyjson_doc_get_root(doc);
    bool symbols = false;
    if (yyjson_is_arr(root)) {
        size_t i, n;
        yyjson_val *option;
        yyjson_arr_foreach(root, i, n, option)
            if (yyjson_equals_str(yyjson_obj_get(option, "name"), "debug"))
                symbols = yyjson_is_true(yyjson_obj_get(option, "value"));
    }
    yyjson_doc_free(doc);
    free(text);
    return symbols;
}

/* Adds the executables of the folders that Meson configured: first the programs that contain
 * the active file, then the installed programs, and then the others. Folders with debug symbols
 * come first, because breakpoints need them. */
static void add_meson(struct list *list, const struct wsap_debug_context *context, const struct scan *scan)
{
    struct folder { const char *dir; yyjson_doc *targets; } folders[MAX_BUILD_FOLDERS];
    size_t count = 0, symbols = 0, limit = list->count + 2 * MAX_PROGRAMS, i, n;
    char path[PATH_MAX], target[256];
    for (i = 0; i < scan->count && count < MAX_BUILD_FOLDERS; i++) {
        if (scan->items[i].kind != MESON || !join(path, scan->items[i].path, "meson-info/intro-targets.json")) continue;
        char *text = read_text(path, MAX_TARGETS);
        struct folder folder = {scan->items[i].path, text ? yyjson_read(text, strlen(text), 0) : NULL};
        free(text);
        if (!folder.targets) continue;
        size_t at = meson_has_symbols(folder.dir) ? symbols++ : count;
        if (at < count) memmove(&folders[at + 1], &folders[at], (count - at) * sizeof(*folders));
        count++;
        folders[at] = folder;
    }
    for (size_t pass = 0; pass < 3 * count; pass++) {
        const char *dir = folders[pass % count].dir;
        yyjson_val *root = yyjson_doc_get_root(folders[pass % count].targets);
        if (!yyjson_is_arr(root)) continue;
        yyjson_val *item;
        yyjson_arr_foreach(root, i, n, item) {
            const char *name = yyjson_get_str(yyjson_obj_get(item, "name"));
            const char *output = yyjson_get_str(yyjson_arr_get_first(yyjson_obj_get(item, "filename")));
            if (list->count >= limit) break;
            if (!name || !output || !yyjson_equals_str(yyjson_obj_get(item, "type"), "executable") ||
                yyjson_is_str(yyjson_obj_get(item, "subproject"))) continue;
            if (pass / count == 0 && !builds_file(item, context->file)) continue;
            if (pass / count == 1 && !yyjson_is_true(yyjson_obj_get(item, "installed"))) continue;
            if (contains_program(list, output)) continue;
            snprintf(target, sizeof(target), "%s:executable", name);
            add_program(list, context->root, "Meson", output,
                        (const char *const[]){"meson", "compile", "-C", dir, target, NULL});
        }
    }
    for (i = 0; i < count; i++) yyjson_doc_free(folders[i].targets);
}

/* Copies the string value of key at line, such as name = "example". */
static bool toml_string(const char *line, const char *key, char *out, size_t size)
{
    size_t length = strlen(key);
    if (strncmp(line, key, length)) return false;
    line += length;
    line += strspn(line, " \t");
    if (*line++ != '=') return false;
    line += strspn(line, " \t");
    char quote = *line++;
    if (quote != '"' && quote != '\'') return false;
    size_t n = strcspn(line, quote == '"' ? "\"\n" : "'\n");
    if (line[n] != quote || !n || n >= size) return false;
    memcpy(out, line, n);
    out[n] = '\0';
    return true;
}

static bool cargo_workspace(const char *manifest)
{
    return !strncmp(manifest, "[workspace", 10) || strstr(manifest, "\n[workspace");
}

/* Finds the folder where Cargo puts the programs of the package in dir. */
static bool cargo_output(const char *dir, char out[PATH_MAX])
{
    const char *custom = getenv("CARGO_TARGET_DIR");
    if (custom && wsap_path_absolute(custom)) return join(out, custom, "debug");
    char parent[PATH_MAX], workspace[PATH_MAX], path[PATH_MAX];
    snprintf(workspace, sizeof(workspace), "%s", dir);
    snprintf(parent, sizeof(parent), "%s", dir);
    do {
        if (!join(path, parent, "Cargo.toml")) return false;
        char *manifest = read_text(path, MAX_SOURCE);
        bool found = manifest && cargo_workspace(manifest);
        free(manifest);
        if (!found) continue;
        snprintf(workspace, sizeof(workspace), "%s", parent);
        break;
    } while (go_up(parent));
    return join(out, workspace, "target/debug");
}

static void add_cargo_program(struct list *list, const char *root, const char *dir, const char *output,
                              const char *name)
{
    char program[PATH_MAX], file[512];
#ifdef _WIN32
    snprintf(file, sizeof(file), "%s.exe", name);
#else
    snprintf(file, sizeof(file), "%s", name);
#endif
    if (!join(program, output, file) || contains_program(list, program)) return;
    wsap_dap_config *config = add_program(list, root, "Cargo", program,
                                          (const char *const[]){"cargo", "build", "--bin", name, NULL});
    char label[600];
    snprintf(label, sizeof(label), "cargo run --bin %s", name);
    set_text(list, &config->label, label);
    set_text(list, &config->cwd, dir);
}

/* Adds the programs of one package. Follows Cargo's rules for the default locations. */
static void add_cargo(struct list *list, const char *root, const char *path, size_t limit)
{
    char dir[PATH_MAX], output[PATH_MAX], package[256] = "", name[256];
    snprintf(dir, sizeof(dir), "%s", path);
    go_up(dir);
    char *manifest = read_text(path, MAX_SOURCE);
    if (!manifest || !cargo_output(dir, output)) {
        free(manifest);
        return;
    }
    enum { OTHER, PACKAGE, PROGRAM } section = OTHER;
    bool main_named = false;
    for (const char *line = manifest; *line && list->count < limit; line = next_line(line)) {
        if (*line == '[')
            section = !strncmp(line, "[package]", 9) ? PACKAGE : !strncmp(line, "[[bin]]", 7) ? PROGRAM : OTHER;
        else if (section == PACKAGE && !*package) (void)toml_string(line, "name", package, sizeof(package));
        else if (section == PROGRAM && toml_string(line, "name", name, sizeof(name)))
            add_cargo_program(list, root, dir, output, name);
        else if (section == PROGRAM && toml_string(line, "path", name, sizeof(name)) && !strcmp(name, "src/main.rs"))
            main_named = true;
    }
    free(manifest);
    if (*package && !main_named && list->count < limit && has_file(dir, "src/main.rs"))
        add_cargo_program(list, root, dir, output, package);
    char programs[PATH_MAX], *names[MAX_NAMES];
    size_t count = *package && join(programs, dir, "src/bin") ? list_folder(programs, names, MAX_NAMES) : 0;
    for (size_t i = 0; i < count; i++) {
        char inner[PATH_MAX];
        if (has_suffix(names[i], ".rs")) names[i][strlen(names[i]) - 3] = '\0';
        else if (!join(inner, programs, names[i]) || !has_file(inner, "main.rs")) *names[i] = '\0';
        if (*names[i] && list->count < limit) add_cargo_program(list, root, dir, output, names[i]);
        free(names[i]);
    }
}

static void suggest_rust(struct list *list, const struct wsap_debug_context *context, const struct scan *scan)
{
    size_t limit = list->count + MAX_PROGRAMS;
    /* The package of the active file comes first. */
    for (int own = 1; own >= 0; own--) {
        for (size_t i = 0; i < scan->count; i++) {
            char dir[PATH_MAX];
            if (scan->items[i].kind != CARGO) continue;
            snprintf(dir, sizeof(dir), "%s", scan->items[i].path);
            go_up(dir);
            if ((context->file && inside(dir, context->file)) == own)
                add_cargo(list, context->root, scan->items[i].path, limit);
        }
    }
}

static bool go_main(const char *text)
{
    return !strncmp(text, "package main", 12) || strstr(text, "\npackage main");
}

/* Writes the name of the Go test around line. */
static bool go_test_at(const char *text, uint32_t line, char *out, size_t size)
{
    bool found = false;
    for (uint32_t i = 0; *text; text = next_line(text)) {
        if (!strncmp(text, "func ", 5))
            found = !strncmp(text + 5, "Test", 4) && identifier(text + 5, out, size);
        else if (*text == '}' && i < line) found = false;
        if (i == line) break;
        i++;
    }
    return found;
}

static wsap_dap_config *add_go(struct list *list, const char *root, const char *dir, bool test, const char *name)
{
    char module[PATH_MAX];
    snprintf(module, sizeof(module), "%s", dir);
    while (!has_file(module, "go.mod")) {
        if (go_up(module) && inside(root, module)) continue;
        snprintf(module, sizeof(module), "%s", dir);
        break;
    }
    const char *package = relative(root, dir);
    bool top = !strcmp(package, ".");
    wsap_dap_config *config = add(list, "Delve", "Go", test ? dir : module, "go %s .%s%s%s%s", test ? "test" : "run",
                                  top ? "" : "/", top ? "" : package, name ? " -run " : "", name ? name : "");
    set_text(list, &config->program, dir);
    set_text(list, &config->options, test ? "{\"mode\":\"test\"}" : "{\"mode\":\"debug\"}");
    if (name) {
        char pattern[256];
        snprintf(pattern, sizeof(pattern), "^%s$", name);
        add_arg(list, config, "-test.run");
        add_arg(list, config, pattern);
    }
    return config;
}

static void suggest_go(struct list *list, const struct wsap_debug_context *context, const struct scan *scan)
{
    char dir[PATH_MAX], name[128];
    if (context->lang == WSAP_LANG_GO && context->file) {
        snprintf(dir, sizeof(dir), "%s", context->file);
        go_up(dir);
        if (has_suffix(context->file, "_test.go")) {
            if (context->text && go_test_at(context->text, context->line, name, sizeof(name)))
                add_go(list, context->root, dir, true, name);
            add_go(list, context->root, dir, true, NULL);
        } else if (context->text && go_main(context->text)) {
            add_go(list, context->root, dir, false, NULL);
        }
    }
    size_t limit = list->count + MAX_PROGRAMS;
    for (size_t i = 0; i < scan->count && list->count < limit; i++) {
        if (scan->items[i].kind != GO_SOURCE) continue;
        snprintf(dir, sizeof(dir), "%s", scan->items[i].path);
        go_up(dir);
        if (contains_program(list, dir)) continue;
        char *text = read_text(scan->items[i].path, MAX_SOURCE);
        if (text && go_main(text)) add_go(list, context->root, dir, false, NULL);
        free(text);
    }
}

static void suggest_native(struct list *list, const struct wsap_debug_context *context, const struct scan *scan)
{
    char path[PATH_MAX];
    add_meson(list, context, scan);
    for (size_t i = 0; i < scan->count; i++) {
        const char *dir = scan->items[i].path;
        size_t limit = list->count + MAX_PROGRAMS;
        switch (scan->items[i].kind) {
        case CMAKE:
            add_programs(list, context->root, "CMake", dir, 3, limit,
                         (const char *const[]){"cmake", "--build", dir, NULL});
            break;
        case MAKE:
            /* Other tools generate a Makefile in their build folder. */
            if (!scan->items[i].depth && !has_file(dir, "CMakeCache.txt")) {
                const char *const build[] = {"make", "-C", dir, NULL};
                add_programs(list, context->root, "Make", dir, 0, limit, build);
                if (join(path, dir, "bin")) add_programs(list, context->root, "Make", path, 0, limit, build);
                if (join(path, dir, "build") && !has_file(path, "CMakeCache.txt") &&
                    !has_file(path, "meson-info/intro-targets.json"))
                    add_programs(list, context->root, "Make", path, 1, limit, build);
            }
            break;
        case ZIG:
        case SWIFT: {
            bool zig = scan->items[i].kind == ZIG;
            size_t first = list->count;
            if (join(path, dir, zig ? "zig-out/bin" : ".build/debug"))
                add_programs(list, context->root, zig ? "Zig" : "Swift", path, 0, limit,
                             (const char *const[]){zig ? "zig" : "swift", "build", NULL});
            for (; first < list->count; first++) set_text(list, &list->items[first].cwd, dir);
            break;
        }
        default:
            break;
        }
    }
}

bool wsap_debug_suggest(const struct wsap_debug_context *context, wsap_dap_config **configs, size_t *count)
{
    struct list list = {0};
    struct scan scan = {0};
    *configs = NULL;
    *count = 0;
    if (context->project) search(context->root, &scan);
    static void (*const languages[])(struct list *, const struct wsap_debug_context *, const struct scan *) = {
        suggest_python, suggest_rust, suggest_go, suggest_native, suggest_js,
    };
    enum { LANGUAGES = sizeof(languages) / sizeof(*languages) };
    size_t first = context->lang == WSAP_LANG_RUST ? 1 : context->lang == WSAP_LANG_GO ? 2 :
                   context->lang == WSAP_LANG_JS || context->lang == WSAP_LANG_TS ? 4 :
                   context->lang == WSAP_LANG_C || context->lang == WSAP_LANG_CPP || context->lang == WSAP_LANG_ZIG ? 3 : 0;
    languages[first](&list, context, &scan);
    for (size_t i = 0; i < LANGUAGES; i++)
        if (i != first) languages[i](&list, context, &scan);
    for (size_t i = 0; i < scan.count; i++) free(scan.items[i].path);
    free(scan.items);
    if (list.failed) {
        wsap_dap_configs_free(list.items, list.count);
        return false;
    }
    *configs = list.items;
    *count = list.count;
    return true;
}

/* --- Adapters --- */

static char *find_lldb(void)
{
    char *path = wsap_find_program("lldb-dap", NULL);
#ifdef __APPLE__
    static const char *const places[] = {
        "/Library/Developer/CommandLineTools/usr/bin/lldb-dap",
        "/Applications/Xcode.app/Contents/Developer/usr/bin/lldb-dap",
        "/opt/homebrew/opt/llvm/bin/lldb-dap", "/usr/local/opt/llvm/bin/lldb-dap",
    };
    for (size_t i = 0; !path && i < sizeof(places) / sizeof(*places); i++) path = wsap_find_program(places[i], NULL);
#elif !defined(_WIN32)
    /* Debian and Ubuntu add the version to the name. */
    for (int version = 30; !path && version >= 18; version--) {
        char name[24];
        snprintf(name, sizeof(name), "lldb-dap-%d", version);
        path = wsap_find_program(name, NULL);
    }
#endif
    return path;
}

static char *find_delve(void)
{
    char *path = wsap_find_program("dlv", NULL);
    const char *gopath = getenv("GOPATH"), *home = getenv("HOME");
#ifdef _WIN32
    if (!home) home = getenv("USERPROFILE");
#endif
    char place[PATH_MAX];
    if (!path && gopath && *gopath && join(place, gopath, "bin/dlv")) path = wsap_find_program(place, NULL);
    if (!path && home && *home && join(place, home, "go/bin/dlv")) path = wsap_find_program(place, NULL);
    return path;
}

bool wsap_debug_resolve(wsap_dap_config *config, const char *python)
{
    /* A configuration with its own arguments names the program that they belong to. */
    if (!config->adapter || config->adapter_arg_count) return true;
    static const char *const debugpy[] = {"-Xfrozen_modules=off", "-m", "debugpy.adapter", NULL};
    static const char *const gdb[] = {"-i=dap", NULL};
    static const char *const delve[] = {"dap", "--listen=127.0.0.1:0", NULL};
    /* The server warns about its own use of old functions. */
    const char *js[] = {"--no-deprecation", NULL, "0", "127.0.0.1", NULL};
    const char *const *args = NULL;
    char *path = NULL, *server = NULL;
    if (!strcasecmp(config->adapter, "Debugpy")) {
        path = strdup(python ? python : "python3");
        args = debugpy;
        config->kind = WSAP_DAP_DEBUGPY;
    } else if (!strcasecmp(config->adapter, "CodeLLDB") || !strcasecmp(config->adapter, "GDB") ||
               !strcmp(config->adapter, "lldb-dap")) {
        bool prefer_gdb = !strcasecmp(config->adapter, "GDB");
        path = prefer_gdb ? NULL : find_lldb();
        if (!path && (path = wsap_find_program("gdb", NULL))) args = gdb;
        if (!path && prefer_gdb) path = find_lldb();
        if (!path) path = strdup("lldb-dap");
    } else if (!strcasecmp(config->adapter, "Delve")) {
        path = find_delve();
        if (!path) path = strdup("dlv");
        args = delve;
        config->kind = WSAP_DAP_DELVE;
    } else if (!strcasecmp(config->adapter, "JavaScript")) {
        path = wsap_node_program();
        server = wsap_js_debug_server();
        if (!path || !server) {
            free(path);
            free(server);
            return true;
        }
        js[1] = server;
        args = js;
        config->kind = WSAP_DAP_JS;
    } else {
        return true;
    }
    if (!path) {
        free(server);
        return false;
    }
    free(config->adapter);
    config->adapter = path;
    struct list list = {0};
    for (; args && *args; args++) add_to(&list, &config->adapter_args, &config->adapter_arg_count, *args);
    free(server);
    return !list.failed;
}

/* --- debug.json --- */

char *wsap_debug_list_entry(const char *text, const char *json, size_t *offset)
{
    size_t depth = 0, level = 0, end = 0, last = 0;
    bool found = false;
    for (size_t i = 0; text[i] && !found; i++) {
        char c = text[i];
        if (c == '/' && text[i + 1] == '/') {
            i += strcspn(text + i, "\n");
            if (!text[i]) break;
            continue;
        }
        if (c == '/' && text[i + 1] == '*') {
            const char *close = strstr(text + i + 2, "*/");
            if (!close) return NULL;
            i = (size_t)(close - text) + 1;
            continue;
        }
        if (isspace((unsigned char)c)) continue;
        if (c == ']' && level && depth == level) {
            end = i;
            found = true;
            continue;
        }
        if (c == '[' || c == '{') {
            depth++;
            if (c == '[' && !level) level = depth;
        } else if ((c == ']' || c == '}') && depth) {
            depth--;
        } else if (c == '"') {
            for (i++; text[i] && text[i] != '"'; i++)
                if (text[i] == '\\' && text[i + 1]) i++;
            if (!text[i]) return NULL;
        }
        last = i;
    }
    if (!found) return NULL;
    size_t lines = 1, indent = level * 4;
    for (const char *p = json; *p; p++) lines += *p == '\n';
    char *entry = malloc(strlen(json) + lines * indent + 4), *out = entry;
    if (!entry) return NULL;
    if (text[last] != '[' && text[last] != ',') *out++ = ',';
    for (const char *p = json; *p; p = next_line(p)) {
        size_t length = strcspn(p, "\n");
        *out++ = '\n';
        memset(out, ' ', indent);
        memcpy(out + indent, p, length);
        out += indent + length;
    }
    if (!memchr(text + last, '\n', end - last)) *out++ = '\n';
    *out = '\0';
    *offset = last + 1;
    return entry;
}
