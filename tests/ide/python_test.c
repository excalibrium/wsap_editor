#define _XOPEN_SOURCE 700
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "ide/python/python.h"
#include "ide/settings.h"
#include "platform/program.h"
#include "../test_support.h"

#include <assert.h>

static void environment(const char *dir)
{
    char path[PATH_MAX], exe[PATH_MAX];
    test_path_join(path, sizeof(path), dir, WSAP_PYTHON_BIN);
    test_mkdir_p(path);
    test_path_join(exe, sizeof(exe), path, WSAP_PYTHON_EXE);
    test_write_string(exe, "");
#ifndef _WIN32
    assert(chmod(exe, 0755) == 0);
#endif
    test_path_join(path, sizeof(path), dir, "pyvenv.cfg");
    test_write_string(path, "include-system-site-packages = false\n");
    assert(wsap_python_venv_is_valid(dir));
    char *selected = wsap_python_interpreter(dir);
    assert(selected && !strcmp(selected, exe));
    free(selected);
    char *env[3];
    assert(wsap_python_environment(dir, env));
    assert(!strcmp(env[0] + strlen("VIRTUAL_ENV="), dir));
    assert(!strncmp(env[1] + strlen("PATH="), dir, strlen(dir)) && !env[2]);
    free(env[0]);
    free(env[1]);
}

int main(void)
{
    char root[PATH_MAX], a[PATH_MAX], b[PATH_MAX], path[PATH_MAX], home[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "interpreter");
    test_env_isolate(root);
    assert(!setenv("VIRTUAL_ENV", "", 1));
    assert(!setenv("CONDA_PREFIX", "", 1));
    test_path_join(home, sizeof(home), getenv("HOME"), ".virtualenvs/another");
    environment(home);
    test_path_join(a, sizeof(a), root, "A project");
    test_path_join(b, sizeof(b), root, "B project");
    test_mkdir_p(a);
    test_mkdir_p(b);
    char **found;
    size_t n = wsap_python_list_venvs(a, NULL, &found);
    assert(n && strstr(found[n - 1], "another"));
    wsap_python_free_venvs(found, n);
    assert(!wsap_python_detect_venv(a, NULL, NULL));
    char venv[PATH_MAX];
    test_path_join(venv, sizeof(venv), a, ".venv");
    environment(venv);
    char *local = wsap_python_detect_venv(a, NULL, NULL);
    assert(local && strstr(local, "A project/.venv"));
    free(local);

    /* Interpreter path normalizes to its venv root; invalid system path returns NULL. */
    char exe[PATH_MAX], nested[PATH_MAX];
    test_path_join(exe, sizeof(exe), venv, WSAP_PYTHON_BIN "/" WSAP_PYTHON_EXE);
    char *norm = wsap_python_normalize_venv(exe);
    assert(norm && !strcmp(norm, venv));
    free(norm);
    assert(!wsap_python_normalize_venv("/bin/python3"));
    assert(!wsap_python_environment(venv, NULL));
    assert(!setenv("VIRTUAL_ENV", venv, 1));
    assert(!setenv("CONDA_PREFIX", venv, 1));
    test_path_join(nested, sizeof(nested), b, "sub/app.py");
    n = wsap_python_list_venvs(b, nested, &found);
    assert(n > 0);
    wsap_python_free_venvs(found, n);
    assert(!setenv("VIRTUAL_ENV", "", 1));
    assert(!setenv("CONDA_PREFIX", "", 1));

    char conda[PATH_MAX];
    test_path_join(conda, sizeof(conda), root, "conda_env");
    test_path_join(path, sizeof(path), conda, WSAP_PYTHON_BIN);
    test_mkdir_p(path);
    test_path_join(exe, sizeof(exe), path, WSAP_PYTHON_EXE);
    test_write_string(exe, "");
#ifndef _WIN32
    assert(chmod(exe, 0755) == 0);
#endif
    test_path_join(path, sizeof(path), conda, "conda-meta");
    test_mkdir_p(path);
    assert(wsap_python_venv_is_valid(conda));

    wsap_settings settings;
    wsap_settings_init_defaults(&settings);
    assert(wsap_settings_set_python_venv(&settings, NULL, home));
    assert(wsap_settings_set_python_venv(&settings, a, venv));
    assert(wsap_settings_set_python_venv(&settings, b, NULL));
    test_path_join(path, sizeof(path), root, "settings.json");
    assert(wsap_settings_save_file(&settings, path));
    wsap_settings_clear(&settings);
    wsap_settings_init_defaults(&settings);
    assert(wsap_settings_load_file(&settings, path));
    assert(!strcmp(wsap_settings_python_venv(&settings, a), venv));
    assert(!wsap_settings_python_venv(&settings, b));
    assert(!strcmp(wsap_settings_python_venv(&settings, root), home));
    const char *unchanged[] = {"{}", "{\"python_environments\":null}",
                               "{\"python_environments\":[]}"};
    for (size_t i = 0; i < sizeof(unchanged) / sizeof(unchanged[0]); ++i) {
        test_write_string(path, unchanged[i]);
        assert(wsap_settings_load_file(&settings, path));
        assert(!strcmp(wsap_settings_python_venv(&settings, a), venv));
        assert(!wsap_settings_python_venv(&settings, b));
    }
    test_write_string(path, "{\"python_environments\":{}}");
    assert(wsap_settings_load_file(&settings, path));
    assert(!settings.python_environment_count);
    assert(!strcmp(wsap_settings_python_venv(&settings, a), home));
    assert(wsap_settings_set_python_venv(&settings, a, venv));
    assert(wsap_settings_set_python_venv(&settings, b, NULL));
    assert(wsap_settings_set_python_venv(&settings, NULL, NULL));
    assert(wsap_settings_set_python_venv(&settings, a, NULL));
    assert(wsap_settings_set_python_venv(&settings, b, NULL));
    assert(!settings.python_environment_count);
    wsap_settings_clear(&settings);
    test_temp_dir_remove(root);
    return 0;
}
