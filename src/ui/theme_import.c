#define _POSIX_C_SOURCE 200809L

#include "ui/theme_import.h"

#ifdef WSAP_HAS_LIBARCHIVE

#include "editor/syntax.h"

#include <archive.h>
#include <archive_entry.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <yyjson.h>

#define MAX_FILES 256u
#define MAX_VARIANTS 128u
#define MAX_PATH_BYTES 512u
#define MAX_JSON_BYTES (2u * 1024u * 1024u)
#define MAX_TOTAL_JSON (12u * 1024u * 1024u)

typedef struct theme_file {
    char path[MAX_PATH_BYTES];
    char *data;
    size_t len;
    yyjson_doc *doc;
    bool loading;
} theme_file;

typedef struct theme_package {
    theme_file files[MAX_FILES];
    size_t count;
    size_t variants;
    size_t processed;
    const char *source;
    wsap_theme_entry *head;
    wsap_theme_entry **tail;
} theme_package;

static const char *string_field(yyjson_val *object, const char *key)
{
    yyjson_val *value = yyjson_obj_get(object, key);
    const char *s = yyjson_get_str(value);
    return s && *s && strlen(s) == yyjson_get_len(value) ? s : NULL;
}

static bool color(yyjson_val *object, const char *key, wui_tk_color *out)
{
    const char *s = string_field(object, key);
    wui_tk_color c;
    if (!s || *s != '#' || strlen(s) > 9 ||
        !wui_tk_css_parse_color(wui_tk_str_from(s, strlen(s)), &c)) return false;
    *out = c;
    return true;
}

static bool palette(yyjson_val *obj, bool zed, wsap_theme *t)
{
    bool found = false;
#define MAP(member, zed_key, vs_key) found |= color(obj, zed ? zed_key : vs_key, &t->member)
    if (zed) found |= color(obj, "background", &t->bg);
    MAP(bg, "editor.background", "editor.background");
    MAP(surface, "surface.background", "titleBar.activeBackground");
    MAP(surface, "tab_bar.background", "editorGroupHeader.tabsBackground");
    MAP(panel, "panel.background", "sideBar.background");
    MAP(elevated, "elevated_surface.background", "editorWidget.background");
    MAP(border, "border", "panel.border");
    MAP(fg, "text", "foreground");
    MAP(fg, "editor.foreground", "editor.foreground");
    MAP(fg_muted, "text.muted", "descriptionForeground");
    MAP(accent, "border.focused", "focusBorder");
    MAP(accent, "text.accent", "button.background");
    MAP(accent_hover, "link_text.hover", "button.hoverBackground");
    MAP(hover, "element.hover", "list.hoverBackground");
    MAP(active, "element.selected", "list.activeSelectionBackground");
    MAP(find_match, "search.match_background", "editor.findMatchHighlightBackground");
    MAP(find_active, "editor.highlighted_line.background", "editor.findMatchBackground");
    MAP(line_active, "editor.active_line.background", "editor.lineHighlightBackground");
    MAP(gutter_fg, "editor.line_number", "editorLineNumber.foreground");
    MAP(gutter_active_fg, "editor.active_line_number", "editorLineNumber.activeForeground");
    MAP(error, "error", "editorError.foreground");
    MAP(warning, "warning", "editorWarning.foreground");
    MAP(info, "info", "editorInfo.foreground");
    MAP(hint, "hint", "editorHint.foreground");
    MAP(diff_added, "version_control.added", "editorGutter.addedBackground");
    MAP(diff_modified, "version_control.modified", "editorGutter.modifiedBackground");
    MAP(diff_deleted, "version_control.deleted", "editorGutter.deletedBackground");
    /* Some Zed themes only specify version_control. Prefer explicit file
     * status colors when the theme also supplies them. */
    if (zed) {
        if (t->diff_added.a) t->git_added = t->diff_added;
        if (t->diff_modified.a) t->git_modified = t->diff_modified;
        if (t->diff_deleted.a) t->git_deleted = t->diff_deleted;
    }
    MAP(git_added, "created", "gitDecoration.addedResourceForeground");
    MAP(git_modified, "modified", "gitDecoration.modifiedResourceForeground");
    MAP(git_deleted, "deleted", "gitDecoration.deletedResourceForeground");
    MAP(whitespace, "editor.invisible", "editorWhitespace.foreground");
#undef MAP
    if (zed) {
        yyjson_val *player = yyjson_arr_get(yyjson_obj_get(obj, "players"), 0);
        found |= color(player, "cursor", &t->caret);
        found |= color(player, "selection", &t->selection);
    } else {
        found |= color(obj, "editorCursor.foreground", &t->caret);
        found |= color(obj, "editor.selectionBackground", &t->selection);
        found |= color(obj, "button.foreground", &t->accent_fg);
    }
    static const char *const ansi[] = {
        "black", "red", "green", "yellow", "blue", "magenta", "cyan", "white"
    };
    for (size_t i = 0; i < 16; i++) {
        const char *name = ansi[i % 8];
        char key[48];
        if (zed) snprintf(key, sizeof(key), "terminal.ansi.%s%s", i >= 8 ? "bright_" : "", name);
        else snprintf(key, sizeof(key), "terminal.ansi%s%c%s", i >= 8 ? "Bright" : "",
                      toupper((unsigned char)name[0]), name + 1);
        wui_tk_color c;
        if (color(obj, key, &c)) {
            t->ansi[i] = wui_tk_color_to_argb32(c);
            found = true;
        }
    }
    return found;
}

static bool zed_style(yyjson_val *style, wsap_theme *t)
{
    bool found = palette(style, true, t);
    static const char *const keys[] = {
        [WSAP_TOK_KEYWORD] = "keyword", [WSAP_TOK_TYPE] = "type",
        [WSAP_TOK_STRING] = "string", [WSAP_TOK_COMMENT] = "comment",
        [WSAP_TOK_NUMBER] = "number", [WSAP_TOK_FUNCTION] = "function",
        [WSAP_TOK_CONSTANT] = "constant", [WSAP_TOK_OPERATOR] = "operator",
        [WSAP_TOK_PUNCTUATION] = "punctuation", [WSAP_TOK_PREPROC] = "preproc",
        [WSAP_TOK_ATTRIBUTE] = "attribute", [WSAP_TOK_HEADING] = "title",
        [WSAP_TOK_EMPHASIS] = "emphasis.strong", [WSAP_TOK_LINK] = "link_text",
        [WSAP_TOK_VARIABLE] = "variable", [WSAP_TOK_FIELD] = "property",
        [WSAP_TOK_PROPERTY] = "property", [WSAP_TOK_TAG] = "tag", [WSAP_TOK_ERROR] = "error"
    };
    yyjson_val *syntax = yyjson_obj_get(style, "syntax");
    /* Member access uses the variable color unless a property rule overrides it. */
    found |= color(yyjson_obj_get(syntax, "variable"), "color", &t->tok[WSAP_TOK_FIELD]);
    for (size_t i = 1; i < sizeof(keys) / sizeof(keys[0]); i++) {
        found |= color(yyjson_obj_get(syntax, keys[i]), "color", &t->tok[i]);
    }
    return found;
}

/* Use broad TextMate scopes. A language-specific rule must not recolor
 * every token of that kind in every language. */
static bool apply_scope(const char *s, wui_tk_color c, wsap_theme *t)
{
    static const struct {
        const char *name;
        enum wsap_tok_kind kind;
    } scopes[] = {
        {"keyword", WSAP_TOK_KEYWORD}, {"keyword.control", WSAP_TOK_KEYWORD},
        {"storage", WSAP_TOK_KEYWORD}, {"storage.type", WSAP_TOK_KEYWORD},
        {"entity.name.type", WSAP_TOK_TYPE}, {"support.type", WSAP_TOK_TYPE},
        {"entity.name.class", WSAP_TOK_TYPE}, {"support.class", WSAP_TOK_TYPE},
        {"string", WSAP_TOK_STRING}, {"comment", WSAP_TOK_COMMENT},
        {"constant.numeric", WSAP_TOK_NUMBER}, {"entity.name.function", WSAP_TOK_FUNCTION},
        {"support.function", WSAP_TOK_FUNCTION}, {"constant", WSAP_TOK_CONSTANT},
        {"constant.language", WSAP_TOK_CONSTANT}, {"variable.other.constant", WSAP_TOK_CONSTANT},
        {"keyword.operator", WSAP_TOK_OPERATOR}, {"punctuation", WSAP_TOK_PUNCTUATION},
        {"meta.preprocessor", WSAP_TOK_PREPROC}, {"entity.other.attribute-name", WSAP_TOK_ATTRIBUTE},
        {"markup.heading", WSAP_TOK_HEADING}, {"markup.bold", WSAP_TOK_EMPHASIS},
        {"markup.underline.link", WSAP_TOK_LINK}, {"variable", WSAP_TOK_VARIABLE},
        {"variable.other", WSAP_TOK_VARIABLE}, {"variable.other.readwrite", WSAP_TOK_VARIABLE},
        {"entity.name.variable", WSAP_TOK_VARIABLE}, {"meta.definition.variable.name", WSAP_TOK_VARIABLE},
        {"variable.other.property", WSAP_TOK_PROPERTY},
        {"support.type.property-name", WSAP_TOK_PROPERTY}, {"entity.name.tag", WSAP_TOK_TAG},
        {"invalid", WSAP_TOK_ERROR}
    };
    bool found = false;
    while (s && *s) {
        const char *end = s + strcspn(s, ",");
        const char *next = *end ? end + 1 : end;
        while (s < end && isspace((unsigned char)*s)) s++;
        while (end > s && isspace((unsigned char)end[-1])) end--;
        for (size_t i = 0; i < sizeof(scopes) / sizeof(scopes[0]); i++) {
            if (strlen(scopes[i].name) != (size_t)(end - s) ||
                memcmp(scopes[i].name, s, (size_t)(end - s))) continue;
            t->tok[scopes[i].kind] = c;
            if (scopes[i].kind == WSAP_TOK_VARIABLE || scopes[i].kind == WSAP_TOK_PROPERTY)
                t->tok[WSAP_TOK_FIELD] = c;
            found = true;
            break;
        }
        s = next;
    }
    return found;
}

static bool vscode_tokens(yyjson_val *rules, wsap_theme *t)
{
    bool found = false;
    size_t i, n;
    yyjson_val *rule;
    yyjson_arr_foreach(rules, i, n, rule) {
        wui_tk_color c;
        if (!color(yyjson_obj_get(rule, "settings"), "foreground", &c)) continue;
        yyjson_val *scope = yyjson_obj_get(rule, "scope");
        if (yyjson_is_str(scope)) found |= apply_scope(yyjson_get_str(scope), c, t);
        size_t j, count;
        yyjson_val *item;
        yyjson_arr_foreach(scope, j, count, item) {
            found |= apply_scope(yyjson_get_str(item), c, t);
        }
    }
    return found;
}

/* Archive paths are lookup keys only. No member is extracted to disk. */
static bool safe_path(const char *s)
{
    if (!s || !*s || *s == '/' || strchr(s, '\\') || strchr(s, ':') ||
        strlen(s) >= MAX_PATH_BYTES) return false;
    while (*s) {
        size_t n = strcspn(s, "/");
        if (!n || (n == 2 && !memcmp(s, "..", 2))) return false;
        s += n;
        if (*s) s++;
    }
    return true;
}

static theme_file *lookup(theme_package *pkg, const char *path)
{
    for (size_t i = 0; i < pkg->count; i++) {
        if (!strcmp(pkg->files[i].path, path)) return &pkg->files[i];
    }
    return NULL;
}

static yyjson_val *json_root(theme_file *file)
{
    if (!file) return NULL;
    if (!file->doc) {
        size_t skip = file->len >= 3 && !memcmp(file->data, "\xef\xbb\xbf", 3) ? 3 : 0;
        file->doc = yyjson_read(file->data + skip, file->len - skip,
                               YYJSON_READ_ALLOW_COMMENTS | YYJSON_READ_ALLOW_TRAILING_COMMAS);
    }
    return yyjson_doc_get_root(file->doc);
}

static theme_file *relative_file(theme_package *pkg, theme_file *base, const char *path)
{
    if (!safe_path(path)) return NULL;
    while (!strncmp(path, "./", 2)) path += 2;
    const char *slash = strrchr(base->path, '/');
    int prefix = slash ? (int)(slash - base->path + 1) : 0;
    char full[MAX_PATH_BYTES];
    if (snprintf(full, sizeof(full), "%.*s%s", prefix, base->path, path) >= (int)sizeof(full))
        return NULL;
    return lookup(pkg, full);
}

static bool vscode_style(theme_package *pkg, theme_file *file, wsap_theme *t, unsigned depth)
{
    if (!file || file->loading || depth > 8) return false;
    /* A manifest can reuse a large include chain for every variant. */
    if ((pkg->processed += file->len) > 4u * MAX_TOTAL_JSON) return false;
    yyjson_val *root = json_root(file);
    bool found = false;
    if (yyjson_obj_get(root, "include")) {
        theme_file *base = relative_file(pkg, file, string_field(root, "include"));
        file->loading = true;
        found = vscode_style(pkg, base, t, depth + 1);
        file->loading = false;
        if (!found) return false;
    }
    found |= palette(yyjson_obj_get(root, "colors"), false, t);
    found |= vscode_tokens(yyjson_obj_get(root, "tokenColors"), t);
    return found;
}

static void add_variant(theme_package *pkg, wsap_theme *theme, const char *name)
{
    theme->tok[WSAP_TOK_DEFAULT] = theme->fg;
    for (wsap_theme_entry *e = pkg->head; e; e = e->next) {
        if (!strcmp(name, e->name)) return;
    }
    wsap_theme_entry *entry = wsap_theme_entry_new(theme, name, pkg->source);
    if (!entry) return;
    *pkg->tail = entry;
    pkg->tail = &entry->next;
    pkg->variants++;
}

static void import_zed(theme_package *pkg)
{
    for (size_t i = 0; i < pkg->count; i++) {
        yyjson_val *themes = yyjson_obj_get(json_root(&pkg->files[i]), "themes");
        size_t j, n;
        yyjson_val *row;
        yyjson_arr_foreach(themes, j, n, row) {
            if (pkg->variants >= MAX_VARIANTS) return;
            const char *name = string_field(row, "name");
            const char *mode = string_field(row, "appearance");
            if (!name || !mode || (strcmp(mode, "dark") && strcmp(mode, "light"))) continue;
            wsap_theme theme = *wsap_theme_find(!strcmp(mode, "light") ? "One Light" : "One Dark");
            if (zed_style(yyjson_obj_get(row, "style"), &theme)) add_variant(pkg, &theme, name);
        }
    }
}

static void import_vscode(theme_package *pkg)
{
    theme_file *manifest = lookup(pkg, "extension/package.json");
    if (!manifest) manifest = lookup(pkg, "package.json");
    yyjson_val *contributes = yyjson_obj_get(json_root(manifest), "contributes");
    yyjson_val *themes = yyjson_obj_get(contributes, "themes");
    size_t i, n;
    yyjson_val *row;
    yyjson_arr_foreach(themes, i, n, row) {
        if (i >= MAX_VARIANTS) return;
        theme_file *file = relative_file(pkg, manifest, string_field(row, "path"));
        if (!file) continue;
        const char *name = string_field(row, "label");
        if (name && name[0] == '%') {
            size_t len = strlen(name);
            yyjson_val *labels = json_root(relative_file(pkg, manifest, "package.nls.json"));
            name = len > 2 && name[len - 1] == '%'
                ? yyjson_get_str(yyjson_obj_getn(labels, name + 1, len - 2)) : NULL;
        }
        if (!name) name = string_field(row, "id");
        if (!name) name = string_field(json_root(file), "name");
        if (!name) continue;
        const char *mode = string_field(row, "uiTheme");
        bool light = mode && (!strcmp(mode, "vs") || !strcmp(mode, "hc-light"));
        wsap_theme theme = *wsap_theme_find(light ? "One Light" : "One Dark");
        if (vscode_style(pkg, file, &theme, 0)) add_variant(pkg, &theme, name);
    }
}

static bool read_files(theme_package *pkg, struct archive *ar, bool zed)
{
    size_t entries = 0, total = 0, expanded = 0;
    struct archive_entry *entry;
    int rc;
    while ((rc = archive_read_next_header(ar, &entry)) == ARCHIVE_OK) {
        if (++entries > 4096) return false;
        if (archive_entry_filetype(entry) != AE_IFREG || archive_entry_hardlink(entry) ||
            archive_entry_symlink(entry)) continue;
        int64_t size = archive_entry_size(entry);
        if (size < 0 || (uint64_t)size > 64u * 1024u * 1024u - expanded) return false;
        expanded += (size_t)size;
        const char *path = archive_entry_pathname(entry);
        if (!path) continue;
        while (!strncmp(path, "./", 2)) path += 2;
        if (!safe_path(path) || (zed && strncmp(path, "themes/", 7))) continue;
        const char *ext = strrchr(path, '.');
        if (!ext || (strcasecmp(ext, ".json") && strcasecmp(ext, ".jsonc"))) continue;
        if (!size || strstr(path, "/node_modules/")) continue;
        if (size > MAX_JSON_BYTES || (size_t)size > MAX_TOTAL_JSON - total ||
            pkg->count == MAX_FILES || lookup(pkg, path)) return false;
        total += (size_t)size;
        theme_file *file = &pkg->files[pkg->count++];
        snprintf(file->path, sizeof(file->path), "%s", path);
        file->len = (size_t)size;
        file->data = malloc(file->len);
        if (!file->data || archive_read_data(ar, file->data, file->len) != size) return false;
    }
    return rc == ARCHIVE_EOF;
}

wsap_theme_entry *wsap_theme_import(const char *data, size_t len, bool zed, const char *source)
{
    if (!data || !len || len > 32u * 1024u * 1024u) return NULL;
    theme_package *pkg = calloc(1, sizeof(*pkg));
    if (!pkg) return NULL;
    pkg->tail = &pkg->head;
    pkg->source = source;
    struct archive *ar = archive_read_new();
    if (ar) {
        if (zed) {
            archive_read_support_filter_gzip(ar);
            archive_read_support_format_tar(ar);
        } else {
            archive_read_support_format_zip(ar);
        }
        if (archive_read_open_memory(ar, data, len) == ARCHIVE_OK && read_files(pkg, ar, zed)) {
            if (zed) import_zed(pkg);
            else import_vscode(pkg);
        }
        archive_read_free(ar);
    }
    wsap_theme_entry *list = pkg->head;
    for (size_t i = 0; i < pkg->count; i++) {
        yyjson_doc_free(pkg->files[i].doc);
        free(pkg->files[i].data);
    }
    free(pkg);
    return list;
}

#else

wsap_theme_entry *wsap_theme_import(const char *data, size_t len, bool zed, const char *source)
{
    (void)data;
    (void)len;
    (void)zed;
    (void)source;
    return NULL;
}

#endif
