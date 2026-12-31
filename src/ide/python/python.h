#ifndef WSAP_IDE_PYTHON_H
#define WSAP_IDE_PYTHON_H

#include <stdbool.h>
#include <stddef.h>

/* Returns true when path looks like a valid Python virtualenv or conda prefix. */
bool wsap_python_venv_is_valid(const char *path);

/* Normalizes a venv directory or bin/python* interpreter path to the venv root
 * directory. Returns a heap-allocated path owned by the caller, or NULL. */
char *wsap_python_normalize_venv(const char *path);

/* Detects the configured Python environment or checks .venv/venv/.env/env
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

/* Returns an owned interpreter path in venv, or looks up Python on PATH
 * when venv is empty. Keeps the virtual environment's interpreter symlink. */
char *wsap_python_interpreter(const char *venv);

/* Fills a NULL-terminated array with owned VIRTUAL_ENV and PATH overrides
 * for venv, or no overrides for the system interpreter. Free each entry. */
bool wsap_python_environment(const char *venv, char *env[3]);

#endif
