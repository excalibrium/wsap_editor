#define _XOPEN_SOURCE 700

#include "ide/python/python.h"
#include "platform/path.h"
#include "platform/program.h"
#ifdef _WIN32
#include "platform/win32/utf.h"
#endif

#include <dirent.h>
#include <stdint.h>

static bool path_is_dir(const char *path)
{
    struct stat st;
    return path && path[0] && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool path_exists_file(const char *path)
{
    struct stat st;
    return path && path[0] && stat(path, &st) == 0 && !S_ISDIR(st.st_mode);
}

static bool interpreter_path(const char *venv, char path[PATH_MAX])
{
#ifdef _WIN32
    static const char *const names[] = {"Scripts/python.exe", "python.exe"};
#else
    static const char *const names[] = {"bin/python", "bin/python3"};
#endif
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        int n = snprintf(path, PATH_MAX, "%s/%s", venv, names[i]);
        if (n > 0 && n < PATH_MAX && wsap_program_file(path)) return true;
    }
    return false;
}

char *wsap_python_interpreter(const char *venv)
{
    if (!venv || !*venv) {
        char *python = wsap_find_program(WSAP_PYTHON_EXE, NULL);
#ifndef _WIN32
        if (!python) python = wsap_find_program("python", NULL);
#endif
        return python;
    }
    char path[PATH_MAX];
    return interpreter_path(venv, path) ? strdup(path) : NULL;
}

bool wsap_python_venv_is_valid(const char *path)
{
    char buf[PATH_MAX];
    if (!path_is_dir(path) || !interpreter_path(path, buf)) return false;
    int n = snprintf(buf, sizeof(buf), "%s/pyvenv.cfg", path);
    if (n > 0 && n < PATH_MAX && path_exists_file(buf)) return true;
    n = snprintf(buf, sizeof(buf), "%s/" WSAP_PYTHON_BIN "/activate", path);
    if (n > 0 && n < PATH_MAX && path_exists_file(buf)) return true;
    n = snprintf(buf, sizeof(buf), "%s/conda-meta", path);
    return n > 0 && n < PATH_MAX && path_is_dir(buf);
}

bool wsap_python_environment(const char *venv, char *env[3])
{
    if (!env) return false;
    env[0] = env[1] = env[2] = NULL;
    if (!venv || !*venv) return true;
    const char *old = getenv("PATH");
    size_t n = strlen(venv), olen = old ? strlen(old) : 0u;
    size_t overhead = sizeof("PATH=/" WSAP_PYTHON_BIN WSAP_PATH_SEPARATOR);
    if (n > SIZE_MAX - overhead || olen > SIZE_MAX - overhead - n) return false;
    size_t size = n + olen + overhead;
    char *prefix = malloc(n + sizeof("VIRTUAL_ENV="));
    char *path = malloc(size);
    if (!prefix || !path) {
        free(prefix);
        free(path);
        return false;
    }
    snprintf(prefix, n + sizeof("VIRTUAL_ENV="), "VIRTUAL_ENV=%s", venv);
    snprintf(path, size, "PATH=%s/" WSAP_PYTHON_BIN "%s%s", venv,
             old && *old ? WSAP_PATH_SEPARATOR : "", old ? old : "");
    env[0] = prefix;
    env[1] = path;
    return true;
}

char *wsap_python_normalize_venv(const char *path)
{
    if (!path || !path[0])
        return NULL;
    char *copy = strdup(path);
    if (!copy)
        return NULL;
#ifdef _WIN32
    wsap_forward_slashes(copy);
#endif
    size_t len = strlen(copy);
    size_t min_len = wsap_drive_path(copy) ? 3u : 1u;
    while (len > min_len && copy[len - 1u] == '/')
        copy[--len] = '\0';

    /* A selected interpreter and its environment directory name the same venv. */
    if (!path_is_dir(copy)) {
        char *slash = strrchr(copy, '/');
        if (slash && strncasecmp(slash + 1, "python", 6) == 0) {
            *slash = '\0';
            char *bin_slash = strrchr(copy, '/');
            if (bin_slash && strcasecmp(bin_slash + 1, WSAP_PYTHON_BIN) == 0) {
                *bin_slash = '\0';
            }
        }
    }
    if (!wsap_python_venv_is_valid(copy)) {
        free(copy);
        return NULL;
    }
    char *rp = realpath(copy, NULL);
    if (rp) {
        free(copy);
        return rp;
    }
    return copy;
}

static void push_unique_venv(char ***arr, size_t *count, size_t *cap, const char *cand)
{
    if (*count >= 32u)
        return;
    char *norm = wsap_python_normalize_venv(cand);
    if (!norm)
        return;
    for (size_t i = 0u; i < *count; i++) {
        if (strcmp((*arr)[i], norm) == 0) {
            free(norm);
            return;
        }
    }
    if (*count == *cap) {
        size_t ncap = *cap ? (*cap * 2u) : 8u;
        char **next = realloc(*arr, ncap * sizeof(*next));
        if (!next) {
            free(norm);
            return;
        }
        *arr = next;
        *cap = ncap;
    }
    (*arr)[(*count)++] = norm;
}

static void probe_dir_venvs(const char *dir, char ***arr, size_t *count, size_t *cap)
{
    static const char *const k_names[] = { ".venv", "venv", ".env", "env" };
    if (!dir || !dir[0])
        return;
    size_t dlen = strlen(dir);
    for (size_t i = 0u; i < sizeof(k_names) / sizeof(k_names[0]); i++) {
        size_t need = dlen + 1u + strlen(k_names[i]) + 1u;
        char *cand = malloc(need);
        if (!cand)
            return;
        snprintf(cand, need, "%s/%s",
                 (dlen == 1u && dir[0] == '/') ? "" : dir, k_names[i]);
        push_unique_venv(arr, count, cap, cand);
        free(cand);
    }
}

static void scan_venv_container(const char *dir, char ***arr, size_t *count, size_t *cap)
{
    if (!path_is_dir(dir) || *count >= 32u)
        return;
    DIR *dp = opendir(dir);
    if (!dp)
        return;
    struct dirent *ent;
    while ((ent = readdir(dp)) != NULL && *count < 32u) {
        if (ent->d_name[0] == '.')
            continue;
        size_t need = strlen(dir) + 1u + strlen(ent->d_name) + 1u;
        char *cand = malloc(need);
        if (!cand)
            break;
        snprintf(cand, need, "%s/%s", dir, ent->d_name);
        push_unique_venv(arr, count, cap, cand);
        free(cand);
    }
    closedir(dp);
}

static void strip_parent_dir(char *path)
{
    size_t len = strlen(path);
    size_t min_len = wsap_drive_path(path) ? 3u : 1u;
    while (len > min_len && path[len - 1u] == '/')
        path[--len] = '\0';
    char *slash = strrchr(path, '/');
    if (!slash) {
        path[0] = '\0';
    } else if (slash == path || (min_len == 3u && slash == path + 2u)) {
        slash[1] = '\0';
    } else {
        *slash = '\0';
    }
}

static size_t list_venvs(const char *project_root, const char *file_path,
                         char ***out_paths, bool include_home)
{
    if (!out_paths)
        return 0u;
    *out_paths = NULL;
    char **arr = NULL;
    size_t count = 0u;
    size_t cap = 0u;

    /* Walk from active file directory up to project_root (if inside). */
    char *root_norm = (project_root && project_root[0]) ? realpath(project_root, NULL) : NULL;
    const char *eff_root = root_norm ? root_norm : project_root;
    if (file_path && file_path[0]) {
        char *dir = realpath(file_path, NULL);
        if (!dir)
            dir = strdup(file_path);
        if (dir) {
            if (!path_is_dir(dir))
                strip_parent_dir(dir);
            for (int depth = 0; depth < 12 && dir[0]; depth++) {
                probe_dir_venvs(dir, &arr, &count, &cap);
                if (eff_root && strcmp(dir, eff_root) == 0)
                    break;
                if (strcmp(dir, "/") == 0 || (wsap_drive_path(dir) && dir[3] == '\0'))
                    break;
                strip_parent_dir(dir);
            }
            free(dir);
        }
    }

    /* Probe project_root and up to two parents for monorepo backend/ layouts. */
    if (eff_root && eff_root[0]) {
        char *cur = strdup(eff_root);
        if (cur) {
            for (int up = 0; up < 3 && cur[0]; up++) {
                probe_dir_venvs(cur, &arr, &count, &cap);
                if (strcmp(cur, "/") == 0 || (wsap_drive_path(cur) && cur[3] == '\0'))
                    break;
                strip_parent_dir(cur);
            }
            free(cur);
        }
    }
    free(root_norm);

    const char *venv_env = getenv("VIRTUAL_ENV");
    if (venv_env && venv_env[0])
        push_unique_venv(&arr, &count, &cap, venv_env);
    const char *conda_env = getenv("CONDA_PREFIX");
    if (conda_env && conda_env[0])
        push_unique_venv(&arr, &count, &cap, conda_env);

    const char *home = getenv("HOME");
#ifdef _WIN32
    if (!home || !home[0]) home = getenv("USERPROFILE");
#endif
    if (include_home && home && home[0]) {
        static const char *const k_dirs[] = {
            ".virtualenvs",
            ".local/share/virtualenvs",
            "miniconda3/envs",
            "anaconda3/envs",
            "miniforge3/envs",
        };
        for (size_t i = 0u; i < sizeof(k_dirs) / sizeof(k_dirs[0]); i++) {
            size_t need = strlen(home) + 1u + strlen(k_dirs[i]) + 1u;
            char *p = malloc(need);
            if (!p)
                break;
            snprintf(p, need, "%s/%s", home, k_dirs[i]);
            scan_venv_container(p, &arr, &count, &cap);
            free(p);
        }
    }

    *out_paths = arr;
    return count;
}

size_t wsap_python_list_venvs(const char *project_root, const char *file_path,
                              char ***out_paths)
{
    return list_venvs(project_root, file_path, out_paths, true);
}

void wsap_python_free_venvs(char **paths, size_t count)
{
    if (!paths)
        return;
    for (size_t i = 0u; i < count; i++)
        free(paths[i]);
    free(paths);
}

char *wsap_python_detect_venv(const char *project_root, const char *file_path,
                              const char *configured_venv)
{
    if (configured_venv && configured_venv[0]) {
        char *norm = wsap_python_normalize_venv(configured_venv);
        if (norm)
            return norm;
    }
    char **list = NULL;
    size_t count = list_venvs(project_root, file_path, &list, false);
    char *best = count ? list[0] : NULL;
    if (count) list[0] = NULL;
    wsap_python_free_venvs(list, count);
    return best;
}
