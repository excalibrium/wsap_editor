#define _XOPEN_SOURCE 700

#include "ide/settings.h"

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <yyjson.h>

#define WSAP_MAX_RECENT_PROJECTS 20u
#define WSAP_SETTINGS_MAX_FILE_BYTES (16u * 1024u * 1024u)
#define WSAP_BOTTOM_DOCK_MAX_HEIGHT 16384.0f

static char *dup_str(const char *s)
{
    if (!s) {
        return NULL;
    }
    size_t n = strlen(s);
    char *out = malloc(n + 1u);
    if (!out) {
        return NULL;
    }
    memcpy(out, s, n + 1u);
    return out;
}

static bool set_str(char **slot, const char *val)
{
    char *copy = val ? dup_str(val) : NULL;
    if (val && !copy) {
        return false;
    }
    free(*slot);
    *slot = copy;
    return true;
}

static float clamp_f(float v, float lo, float hi)
{
    if (!isfinite(v) || v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

static uint32_t clamp_u32(uint32_t v, uint32_t lo, uint32_t hi)
{
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

static bool ensure_parent_dirs(const char *path)
{
    char *copy = dup_str(path);
    if (!copy) {
        return false;
    }
    for (char *p = copy + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(copy, 0755) != 0 && errno != EEXIST) {
                free(copy);
                return false;
            }
            *p = '/';
        }
    }
    free(copy);
    return true;
}

static char *join_config_file(const char *filename)
{
    const char *xdg = getenv("XDG_CONFIG_HOME");
    char *base = NULL;
    if (xdg && xdg[0]) {
        base = dup_str(xdg);
    } else {
        const char *home = getenv("HOME");
        if (!home || !home[0]) {
            return NULL;
        }
        size_t len = strlen(home) + sizeof("/.config");
        base = malloc(len);
        if (!base) {
            return NULL;
        }
        snprintf(base, len, "%s/.config", home);
    }
    if (!base) {
        return NULL;
    }
    size_t blen = strlen(base);
    while (blen > 1u && base[blen - 1u] == '/') {
        base[--blen] = '\0';
    }
    size_t total = blen + sizeof("/wsap_editor/") + strlen(filename);
    char *out = malloc(total);
    if (!out) {
        free(base);
        return NULL;
    }
    snprintf(out, total, "%s/wsap_editor/%s", base, filename);
    free(base);
    return out;
}

char *wsap_settings_config_path(void)
{
    return join_config_file("settings.json");
}

char *wsap_settings_session_path(void)
{
    return join_config_file("session.json");
}

char *wsap_settings_keymap_path(void)
{
    return join_config_file("keymap.json");
}

char *wsap_settings_tasks_path(void)
{
    return join_config_file("tasks.json");
}

void wsap_settings_init_defaults(wsap_settings *s)
{
    if (!s) {
        return;
    }
    memset(s, 0, sizeof(*s));
    s->theme_name = dup_str("One Dark");
    s->dark_mode = true;
    s->ui_font_family = dup_str("sans-serif");
    s->ui_font_size = WSAP_DEFAULT_UI_FONT_SIZE;
    s->buffer_font_family = dup_str("monospace");
    s->buffer_font_size = WSAP_DEFAULT_BUFFER_FONT_SIZE;
    s->terminal_font_family = dup_str("monospace");
    s->terminal_font_size = WSAP_DEFAULT_TERMINAL_FONT_SIZE;
    s->tab_size = 4u;
    s->soft_tabs = true;
    s->soft_wrap = false;
    s->line_numbers = 1u;
    s->inlay_hints = true;
    s->show_minimap = true;
    s->indent_guides = WSAP_INDENT_GUIDES_DEFAULT;
    s->show_whitespaces = WSAP_SHOW_WHITESPACES_SELECTION;
    s->format_on_save = false;
    s->autosave_ms = 0u;
    s->left_dock_width = 280.0f;
    s->right_dock_width = 300.0f;
    s->bottom_dock_height = WSAP_BOTTOM_DOCK_DEFAULT_HEIGHT;
    s->left_dock_open = true;
    s->right_dock_open = false;
    s->bottom_dock_open = false;
    s->left_dock_panel = dup_str("project");
    s->profile_name = dup_str("Default");
    s->lsp_enabled = true;
    s->vim_mode = false;
    s->show_fps_overlay = false;
    s->fps_overlay_flags = WSAP_FPS_METRIC_DEFAULT;
    s->vsync = true;
    s->trust_all_worktrees = false;
}

static void free_string_array(char **arr, size_t count)
{
    for (size_t i = 0u; i < count; i++) {
        free(arr[i]);
    }
    free(arr);
}

void wsap_settings_clear(wsap_settings *s)
{
    if (!s) {
        return;
    }
    free(s->theme_name);
    free(s->ui_font_family);
    free(s->buffer_font_family);
    free(s->terminal_font_family);
    free(s->left_dock_panel);
    free(s->profile_name);
    free(s->python_venv);
    free(s->icon_pack);
    free_string_array(s->recent_projects, s->recent_project_count);
    free_string_array(s->trusted_paths, s->trusted_path_count);
    for (size_t i = 0u; i < s->profile_count; i++) {
        free(s->profiles[i].name);
        free(s->profiles[i].theme_name);
    }
    free(s->profiles);
    memset(s, 0, sizeof(*s));
}

static void load_str_field(yyjson_val *obj, const char *key, char **slot)
{
    yyjson_val *v = yyjson_obj_get(obj, key);
    if (v && yyjson_is_str(v)) {
        set_str(slot, yyjson_get_str(v));
    }
}

static void load_bool_field(yyjson_val *obj, const char *key, bool *slot)
{
    yyjson_val *v = yyjson_obj_get(obj, key);
    if (v && yyjson_is_bool(v)) {
        *slot = yyjson_get_bool(v);
    }
}

static void load_float_field(yyjson_val *obj, const char *key, float *slot, float lo, float hi)
{
    yyjson_val *v = yyjson_obj_get(obj, key);
    if (v && yyjson_is_num(v)) {
        double d = yyjson_get_num(v);
        if (isfinite(d)) {
            if (d < (double)lo) {
                *slot = lo;
            } else if (d > (double)hi) {
                *slot = hi;
            } else {
                *slot = clamp_f((float)d, lo, hi);
            }
        }
    }
}

static void load_u32_field(yyjson_val *obj, const char *key, uint32_t *slot, uint32_t lo, uint32_t hi)
{
    yyjson_val *v = yyjson_obj_get(obj, key);
    if (v && yyjson_is_int(v)) {
        if (yyjson_is_sint(v)) {
            int64_t n = yyjson_get_sint(v);
            if (n <= (int64_t)lo) {
                *slot = lo;
            } else if (n >= (int64_t)hi) {
                *slot = hi;
            } else {
                *slot = clamp_u32((uint32_t)n, lo, hi);
            }
        } else {
            uint64_t n = yyjson_get_uint(v);
            if (n <= (uint64_t)lo) {
                *slot = lo;
            } else if (n >= (uint64_t)hi) {
                *slot = hi;
            } else {
                *slot = clamp_u32((uint32_t)n, lo, hi);
            }
        }
    }
}

static void load_string_array(yyjson_val *obj, const char *key, char ***arr, size_t *count)
{
    yyjson_val *v = yyjson_obj_get(obj, key);
    if (!v || !yyjson_is_arr(v)) {
        return;
    }
    size_t n = yyjson_arr_size(v);
    char **out = n > 0u ? calloc(n, sizeof(char *)) : NULL;
    if (n > 0u && !out) {
        return;
    }
    size_t kept = 0u;
    size_t idx = 0u;
    size_t max = 0u;
    yyjson_val *el = NULL;
    yyjson_arr_foreach(v, idx, max, el) {
        if (yyjson_is_str(el)) {
            char *copy = dup_str(yyjson_get_str(el));
            if (copy) {
                out[kept++] = copy;
            }
        }
    }
    free_string_array(*arr, *count);
    *arr = out;
    *count = kept;
}

/* Indexed by enum wsap_guide_coloring. */
static const char *const GUIDE_COLORING_NAMES[] = { "disabled", "fixed", "indent_aware" };
/* Indexed by enum wsap_show_whitespaces. */
static const char *const SHOW_WHITESPACES_NAMES[] = {
    "selection", "none", "all", "boundary", "trailing",
};

/* Returns the index of the string obj[key] in names, or fallback for any other value. */
static unsigned load_choice(yyjson_val *obj, const char *key, const char *const *names,
                            size_t count, unsigned fallback)
{
    const char *name = yyjson_get_str(yyjson_obj_get(obj, key));
    for (size_t i = 0u; name && i < count; i++) {
        if (strcmp(name, names[i]) == 0) return (unsigned)i;
    }
    return fallback;
}

static void load_indent_guides(yyjson_val *root, wsap_indent_guides *guides)
{
    yyjson_val *obj = yyjson_obj_get(root, "indent_guides");
    load_bool_field(obj, "enabled", &guides->enabled);
    load_u32_field(obj, "line_width", &guides->line_width, 1u, WSAP_GUIDE_MAX_WIDTH);
    load_u32_field(obj, "active_line_width", &guides->active_line_width, 1u, WSAP_GUIDE_MAX_WIDTH);
    guides->coloring = load_choice(obj, "coloring", GUIDE_COLORING_NAMES, 3u, guides->coloring);
    unsigned background = load_choice(obj, "background_coloring", GUIDE_COLORING_NAMES, 3u,
                                      guides->background_coloring);
    if (background != WSAP_GUIDE_COLORING_FIXED) guides->background_coloring = background;
}

static void load_profiles(yyjson_val *obj, wsap_settings *s)
{
    yyjson_val *v = yyjson_obj_get(obj, "profiles");
    if (!v || !yyjson_is_arr(v)) {
        return;
    }
    size_t n = yyjson_arr_size(v);
    wsap_settings_profile *out = n > 0u ? calloc(n, sizeof(*out)) : NULL;
    if (n > 0u && !out) {
        return;
    }
    size_t kept = 0u;
    size_t idx = 0u;
    size_t max = 0u;
    yyjson_val *el = NULL;
    yyjson_arr_foreach(v, idx, max, el) {
        if (!yyjson_is_obj(el)) {
            continue;
        }
        yyjson_val *name = yyjson_obj_get(el, "name");
        if (!name || !yyjson_is_str(name)) {
            continue;
        }
        wsap_settings_profile *p = &out[kept];
        p->name = dup_str(yyjson_get_str(name));
        p->theme_name = dup_str(s->theme_name ? s->theme_name : "One Dark");
        p->dark_mode = s->dark_mode;
        p->ui_font_size = s->ui_font_size;
        p->buffer_font_size = s->buffer_font_size;
        p->vim_mode = s->vim_mode;
        p->soft_wrap = s->soft_wrap;
        p->line_numbers = s->line_numbers;

        load_str_field(el, "theme_name", &p->theme_name);
        load_bool_field(el, "dark_mode", &p->dark_mode);
        load_float_field(el, "ui_font_size", &p->ui_font_size, 8.0f, 36.0f);
        load_float_field(el, "buffer_font_size", &p->buffer_font_size, 8.0f, 48.0f);
        load_bool_field(el, "vim_mode", &p->vim_mode);
        load_bool_field(el, "soft_wrap", &p->soft_wrap);
        uint32_t ln = p->line_numbers;
        load_u32_field(el, "line_numbers", &ln, 0u, 2u);
        p->line_numbers = (uint8_t)ln;
        kept++;
    }
    for (size_t i = 0u; i < s->profile_count; i++) {
        free(s->profiles[i].name);
        free(s->profiles[i].theme_name);
    }
    free(s->profiles);
    s->profiles = out;
    s->profile_count = kept;
}

bool wsap_settings_load_file(wsap_settings *s, const char *path)
{
    if (!s || !path || !path[0]) {
        return false;
    }
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return false;
    }
    struct stat st;
    if (fstat(fileno(fp), &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size < 0 || (uint64_t)st.st_size > (uint64_t)WSAP_SETTINGS_MAX_FILE_BYTES) {
        fclose(fp);
        return false;
    }
    size_t len = (size_t)st.st_size;
    char *buf = malloc(len + 1u);
    if (!buf) {
        fclose(fp);
        return false;
    }
    size_t got = len > 0u ? fread(buf, 1u, len, fp) : 0u;
    fclose(fp);
    if (got != len) {
        free(buf);
        return false;
    }
    buf[len] = '\0';

    yyjson_read_flag flags = YYJSON_READ_ALLOW_COMMENTS |
                             YYJSON_READ_ALLOW_TRAILING_COMMAS |
                             YYJSON_READ_ALLOW_BOM;
    yyjson_doc *doc = yyjson_read(buf, len, flags);
    free(buf);
    if (!doc) {
        return false;
    }
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (!yyjson_is_obj(root)) {
        yyjson_doc_free(doc);
        return false;
    }

    load_str_field(root, "theme_name", &s->theme_name);
    load_bool_field(root, "dark_mode", &s->dark_mode);
    load_str_field(root, "ui_font_family", &s->ui_font_family);
    load_float_field(root, "ui_font_size", &s->ui_font_size, 8.0f, 36.0f);
    load_str_field(root, "buffer_font_family", &s->buffer_font_family);
    load_float_field(root, "buffer_font_size", &s->buffer_font_size, 8.0f, 48.0f);
    load_str_field(root, "terminal_font_family", &s->terminal_font_family);
    /* Older configurations used the buffer size in terminals. */
    if (yyjson_obj_get(root, "buffer_font_size") && !yyjson_obj_get(root, "terminal_font_size"))
        s->terminal_font_size = s->buffer_font_size;
    load_float_field(root, "terminal_font_size", &s->terminal_font_size, 8.0f, 48.0f);
    load_u32_field(root, "tab_size", &s->tab_size, 1u, 16u);
    load_bool_field(root, "soft_tabs", &s->soft_tabs);
    load_bool_field(root, "soft_wrap", &s->soft_wrap);
    uint32_t ln = s->line_numbers;
    load_u32_field(root, "line_numbers", &ln, 0u, 2u);
    s->line_numbers = (uint8_t)ln;
    load_bool_field(root, "inlay_hints", &s->inlay_hints);
    load_bool_field(root, "show_minimap", &s->show_minimap);
    load_indent_guides(root, &s->indent_guides);
    s->show_whitespaces = load_choice(root, "show_whitespaces", SHOW_WHITESPACES_NAMES, 5u,
                                      s->show_whitespaces);
    load_bool_field(root, "server_side_decorations", &s->server_side_decorations);
    load_bool_field(root, "format_on_save", &s->format_on_save);
    load_u32_field(root, "autosave_ms", &s->autosave_ms, 0u, 3600000u);
    load_float_field(root, "left_dock_width", &s->left_dock_width, 120.0f, 1200.0f);
    load_float_field(root, "right_dock_width", &s->right_dock_width, 120.0f, 1200.0f);
    load_float_field(root, "bottom_dock_height", &s->bottom_dock_height,
                     WSAP_BOTTOM_DOCK_MIN_HEIGHT, WSAP_BOTTOM_DOCK_MAX_HEIGHT);
    load_bool_field(root, "left_dock_open", &s->left_dock_open);
    load_bool_field(root, "right_dock_open", &s->right_dock_open);
    load_bool_field(root, "bottom_dock_open", &s->bottom_dock_open);
    load_str_field(root, "left_dock_panel", &s->left_dock_panel);
    load_str_field(root, "profile_name", &s->profile_name);
    load_str_field(root, "python_venv", &s->python_venv);
    if (s->python_venv && !s->python_venv[0]) {
        free(s->python_venv);
        s->python_venv = NULL;
    }
    load_str_field(root, "icon_pack", &s->icon_pack);
    if (s->icon_pack && !s->icon_pack[0]) {
        free(s->icon_pack);
        s->icon_pack = NULL;
    }
    load_bool_field(root, "lsp_enabled", &s->lsp_enabled);
    load_bool_field(root, "vim_mode", &s->vim_mode);
    load_bool_field(root, "zed_shortcuts", &s->zed_shortcuts);
    load_bool_field(root, "show_fps_overlay", &s->show_fps_overlay);
    load_u32_field(root, "fps_overlay_flags", &s->fps_overlay_flags, 0u, WSAP_FPS_METRIC_ALL);
    load_bool_field(root, "vsync", &s->vsync);
    load_bool_field(root, "trust_all_worktrees", &s->trust_all_worktrees);
    load_string_array(root, "recent_projects", &s->recent_projects, &s->recent_project_count);
    load_string_array(root, "trusted_paths", &s->trusted_paths, &s->trusted_path_count);
    load_profiles(root, s);

    yyjson_doc_free(doc);
    return true;
}

bool wsap_settings_save_file(const wsap_settings *s, const char *path)
{
    if (!s || !path || !path[0]) {
        return false;
    }
    if (!ensure_parent_dirs(path)) {
        return false;
    }
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc) {
        return false;
    }
    yyjson_mut_val *root = yyjson_mut_obj(mdoc);
    yyjson_mut_doc_set_root(mdoc, root);

    yyjson_mut_obj_add_strcpy(mdoc, root, "theme_name", s->theme_name ? s->theme_name : "One Dark");
    yyjson_mut_obj_add_bool(mdoc, root, "dark_mode", s->dark_mode);
    yyjson_mut_obj_add_strcpy(mdoc, root, "ui_font_family", s->ui_font_family ? s->ui_font_family : "sans-serif");
    yyjson_mut_obj_add_real(mdoc, root, "ui_font_size", (double)s->ui_font_size);
    yyjson_mut_obj_add_strcpy(mdoc, root, "buffer_font_family", s->buffer_font_family ? s->buffer_font_family : "monospace");
    yyjson_mut_obj_add_real(mdoc, root, "buffer_font_size", (double)s->buffer_font_size);
    yyjson_mut_obj_add_strcpy(mdoc, root, "terminal_font_family",
                              s->terminal_font_family ? s->terminal_font_family : "monospace");
    yyjson_mut_obj_add_real(mdoc, root, "terminal_font_size", (double)s->terminal_font_size);
    yyjson_mut_obj_add_uint(mdoc, root, "tab_size", s->tab_size);
    yyjson_mut_obj_add_bool(mdoc, root, "soft_tabs", s->soft_tabs);
    yyjson_mut_obj_add_bool(mdoc, root, "soft_wrap", s->soft_wrap);
    yyjson_mut_obj_add_uint(mdoc, root, "line_numbers", s->line_numbers);
    yyjson_mut_obj_add_bool(mdoc, root, "inlay_hints", s->inlay_hints);
    yyjson_mut_obj_add_bool(mdoc, root, "show_minimap", s->show_minimap);
    unsigned ws_idx = (unsigned)s->show_whitespaces < 5u ? (unsigned)s->show_whitespaces : 0u;
    unsigned gc_idx = (unsigned)s->indent_guides.coloring < 3u
        ? (unsigned)s->indent_guides.coloring : 0u;
    unsigned bg_idx = (unsigned)s->indent_guides.background_coloring < 3u
        ? (unsigned)s->indent_guides.background_coloring : 0u;
    yyjson_mut_obj_add_str(mdoc, root, "show_whitespaces",
                           SHOW_WHITESPACES_NAMES[ws_idx]);
    yyjson_mut_val *guides = yyjson_mut_obj_add_obj(mdoc, root, "indent_guides");
    if (guides) {
        yyjson_mut_obj_add_bool(mdoc, guides, "enabled", s->indent_guides.enabled);
        yyjson_mut_obj_add_uint(mdoc, guides, "line_width", s->indent_guides.line_width);
        yyjson_mut_obj_add_uint(mdoc, guides, "active_line_width", s->indent_guides.active_line_width);
        yyjson_mut_obj_add_str(mdoc, guides, "coloring",
                               GUIDE_COLORING_NAMES[gc_idx]);
        yyjson_mut_obj_add_str(mdoc, guides, "background_coloring",
                               GUIDE_COLORING_NAMES[bg_idx]);
    }
    yyjson_mut_obj_add_bool(mdoc, root, "server_side_decorations", s->server_side_decorations);
    yyjson_mut_obj_add_bool(mdoc, root, "format_on_save", s->format_on_save);
    yyjson_mut_obj_add_uint(mdoc, root, "autosave_ms", s->autosave_ms);
    yyjson_mut_obj_add_real(mdoc, root, "left_dock_width", (double)s->left_dock_width);
    yyjson_mut_obj_add_real(mdoc, root, "right_dock_width", (double)s->right_dock_width);
    yyjson_mut_obj_add_real(mdoc, root, "bottom_dock_height", (double)s->bottom_dock_height);
    yyjson_mut_obj_add_bool(mdoc, root, "left_dock_open", s->left_dock_open);
    yyjson_mut_obj_add_bool(mdoc, root, "right_dock_open", s->right_dock_open);
    yyjson_mut_obj_add_bool(mdoc, root, "bottom_dock_open", s->bottom_dock_open);
    yyjson_mut_obj_add_strcpy(mdoc, root, "left_dock_panel", s->left_dock_panel ? s->left_dock_panel : "project");
    yyjson_mut_obj_add_strcpy(mdoc, root, "profile_name", s->profile_name ? s->profile_name : "Default");
    if (s->python_venv && s->python_venv[0]) {
        yyjson_mut_obj_add_strcpy(mdoc, root, "python_venv", s->python_venv);
    }
    if (s->icon_pack && s->icon_pack[0]) {
        yyjson_mut_obj_add_strcpy(mdoc, root, "icon_pack", s->icon_pack);
    }
    yyjson_mut_obj_add_bool(mdoc, root, "lsp_enabled", s->lsp_enabled);
    yyjson_mut_obj_add_bool(mdoc, root, "vim_mode", s->vim_mode);
    yyjson_mut_obj_add_bool(mdoc, root, "zed_shortcuts", s->zed_shortcuts);
    yyjson_mut_obj_add_bool(mdoc, root, "show_fps_overlay", s->show_fps_overlay);
    yyjson_mut_obj_add_uint(mdoc, root, "fps_overlay_flags", s->fps_overlay_flags);
    yyjson_mut_obj_add_bool(mdoc, root, "vsync", s->vsync);
    yyjson_mut_obj_add_bool(mdoc, root, "trust_all_worktrees", s->trust_all_worktrees);

    yyjson_mut_val *recent = yyjson_mut_arr(mdoc);
    for (size_t i = 0u; i < s->recent_project_count; i++) {
        if (s->recent_projects[i]) {
            yyjson_mut_arr_add_strcpy(mdoc, recent, s->recent_projects[i]);
        }
    }
    yyjson_mut_obj_add_val(mdoc, root, "recent_projects", recent);

    yyjson_mut_val *trusted = yyjson_mut_arr(mdoc);
    for (size_t i = 0u; i < s->trusted_path_count; i++) {
        if (s->trusted_paths[i]) {
            yyjson_mut_arr_add_strcpy(mdoc, trusted, s->trusted_paths[i]);
        }
    }
    yyjson_mut_obj_add_val(mdoc, root, "trusted_paths", trusted);

    yyjson_mut_val *profiles = yyjson_mut_arr(mdoc);
    for (size_t i = 0u; i < s->profile_count; i++) {
        const wsap_settings_profile *p = &s->profiles[i];
        yyjson_mut_val *po = yyjson_mut_obj(mdoc);
        yyjson_mut_obj_add_strcpy(mdoc, po, "name", p->name ? p->name : "");
        yyjson_mut_obj_add_strcpy(mdoc, po, "theme_name", p->theme_name ? p->theme_name : "One Dark");
        yyjson_mut_obj_add_bool(mdoc, po, "dark_mode", p->dark_mode);
        yyjson_mut_obj_add_real(mdoc, po, "ui_font_size", (double)p->ui_font_size);
        yyjson_mut_obj_add_real(mdoc, po, "buffer_font_size", (double)p->buffer_font_size);
        yyjson_mut_obj_add_bool(mdoc, po, "vim_mode", p->vim_mode);
        yyjson_mut_obj_add_bool(mdoc, po, "soft_wrap", p->soft_wrap);
        yyjson_mut_obj_add_uint(mdoc, po, "line_numbers", p->line_numbers);
        yyjson_mut_arr_append(profiles, po);
    }
    yyjson_mut_obj_add_val(mdoc, root, "profiles", profiles);

    size_t out_len = 0u;
    char *json = yyjson_mut_write(mdoc, YYJSON_WRITE_PRETTY_TWO_SPACES, &out_len);
    yyjson_mut_doc_free(mdoc);
    if (!json) {
        return false;
    }

    size_t plen = strlen(path);
    char *tmp = malloc(plen + 8u);
    if (!tmp) {
        free(json);
        return false;
    }
    snprintf(tmp, plen + 8u, "%s.tmp", path);
    FILE *fp = fopen(tmp, "wb");
    if (!fp) {
        free(tmp);
        free(json);
        return false;
    }
    bool ok = (fwrite(json, 1u, out_len, fp) == out_len);
    if (fflush(fp) != 0) {
        ok = false;
    }
    if (fclose(fp) != 0) {
        ok = false;
    }
    free(json);
    if (!ok || rename(tmp, path) != 0) {
        remove(tmp);
        free(tmp);
        return false;
    }
    free(tmp);
    return true;
}

bool wsap_settings_load(wsap_settings *s)
{
    char *path = wsap_settings_config_path();
    if (!path) {
        return false;
    }
    bool ok = wsap_settings_load_file(s, path);
    free(path);
    return ok;
}

bool wsap_settings_save(const wsap_settings *s)
{
    char *path = wsap_settings_config_path();
    if (!path) {
        return false;
    }
    bool ok = wsap_settings_save_file(s, path);
    free(path);
    return ok;
}

void wsap_settings_zoom_buffer(wsap_settings *s, float delta)
{
    if (!s) {
        return;
    }
    if (delta == 0.0f) {
        s->buffer_font_size = WSAP_DEFAULT_BUFFER_FONT_SIZE;
    } else {
        s->buffer_font_size = clamp_f(s->buffer_font_size + delta, 8.0f, 48.0f);
    }
}

void wsap_settings_zoom_terminal(wsap_settings *s, float delta)
{
    if (!s) return;
    s->terminal_font_size = delta == 0.0f ? WSAP_DEFAULT_TERMINAL_FONT_SIZE
        : clamp_f(s->terminal_font_size + delta, 8.0f, 48.0f);
}

void wsap_settings_zoom_ui(wsap_settings *s, float delta)
{
    if (!s) {
        return;
    }
    if (delta == 0.0f) {
        s->ui_font_size = WSAP_DEFAULT_UI_FONT_SIZE;
    } else {
        s->ui_font_size = clamp_f(s->ui_font_size + delta, 8.0f, 36.0f);
    }
}

void wsap_settings_toggle_mode(wsap_settings *s)
{
    if (!s) {
        return;
    }
    s->dark_mode = !s->dark_mode;
}

bool wsap_settings_cycle_profile(wsap_settings *s)
{
    if (!s || s->profile_count == 0u) {
        return false;
    }
    size_t next = 0u;
    if (s->profile_name) {
        for (size_t i = 0u; i < s->profile_count; i++) {
            if (s->profiles[i].name &&
                strcmp(s->profiles[i].name, s->profile_name) == 0) {
                next = (i + 1u) % s->profile_count;
                break;
            }
        }
    }
    const wsap_settings_profile *p = &s->profiles[next];
    set_str(&s->profile_name, p->name);
    if (p->theme_name) {
        set_str(&s->theme_name, p->theme_name);
    }
    s->dark_mode = p->dark_mode;
    s->ui_font_size = clamp_f(p->ui_font_size, 8.0f, 36.0f);
    s->buffer_font_size = clamp_f(p->buffer_font_size, 8.0f, 48.0f);
    s->vim_mode = p->vim_mode;
    s->soft_wrap = p->soft_wrap;
    s->line_numbers = p->line_numbers <= 2u ? p->line_numbers : 1u;
    return true;
}

bool wsap_settings_add_recent_project(wsap_settings *s, const char *path)
{
    if (!s || !path || !path[0]) {
        return false;
    }
    char *copy = dup_str(path);
    if (!copy) {
        return false;
    }
    wsap_settings_remove_recent_project(s, copy);
    size_t new_count = s->recent_project_count + 1u;
    if (new_count > WSAP_MAX_RECENT_PROJECTS) {
        new_count = WSAP_MAX_RECENT_PROJECTS;
    }
    char **narr = calloc(new_count, sizeof(char *));
    if (!narr) {
        free(copy);
        return false;
    }
    narr[0] = copy;
    size_t keep = new_count - 1u;
    for (size_t i = 0u; i < keep; i++) {
        narr[i + 1u] = s->recent_projects[i];
    }
    for (size_t i = keep; i < s->recent_project_count; i++) {
        free(s->recent_projects[i]);
    }
    free(s->recent_projects);
    s->recent_projects = narr;
    s->recent_project_count = new_count;
    return true;
}

bool wsap_settings_remove_recent_project(wsap_settings *s, const char *path)
{
    if (!s || !path || !path[0]) {
        return false;
    }
    bool removed = false;
    for (size_t i = 0u; i < s->recent_project_count; ) {
        if (s->recent_projects[i] && strcmp(s->recent_projects[i], path) == 0) {
            free(s->recent_projects[i]);
            if (i + 1u < s->recent_project_count) {
                memmove(&s->recent_projects[i], &s->recent_projects[i + 1u],
                        (s->recent_project_count - i - 1u) * sizeof(char *));
            }
            s->recent_project_count--;
            removed = true;
        } else {
            i++;
        }
    }
    return removed;
}

bool wsap_settings_add_trusted_path(wsap_settings *s, const char *path)
{
    if (!s || !path || !path[0]) {
        return false;
    }
    for (size_t i = 0u; i < s->trusted_path_count; i++) {
        if (s->trusted_paths[i] && strcmp(s->trusted_paths[i], path) == 0) {
            return true;
        }
    }
    char **narr = realloc(s->trusted_paths, (s->trusted_path_count + 1u) * sizeof(char *));
    if (!narr) {
        return false;
    }
    s->trusted_paths = narr;
    char *copy = dup_str(path);
    if (!copy) {
        return false;
    }
    s->trusted_paths[s->trusted_path_count++] = copy;
    return true;
}

bool wsap_settings_is_path_trusted(const wsap_settings *s, const char *path)
{
    if (!s || !path || !path[0]) {
        return false;
    }
    if (s->trust_all_worktrees) {
        return true;
    }
    char path_real[PATH_MAX];
    const char *cmp_path = realpath(path, path_real) ? path_real : path;
    for (size_t i = 0u; i < s->trusted_path_count; i++) {
        const char *tp = s->trusted_paths[i];
        if (!tp || !tp[0]) {
            continue;
        }
        char tp_real[PATH_MAX];
        const char *cmp_tp = realpath(tp, tp_real) ? tp_real : tp;
        size_t tlen = strlen(cmp_tp);
        while (tlen > 1u && cmp_tp[tlen - 1u] == '/') {
            tlen--;
        }
        if (tlen == 1u && cmp_tp[0] == '/') {
            if (cmp_path[0] == '/') {
                return true;
            }
            continue;
        }
        if (strncmp(cmp_path, cmp_tp, tlen) == 0 &&
            (cmp_path[tlen] == '\0' || cmp_path[tlen] == '/')) {
            return true;
        }
    }
    return false;
}
