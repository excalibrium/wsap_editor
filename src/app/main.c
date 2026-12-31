#include "ui/app.h"
#ifdef _WIN32
#include "platform/win32/utf.h"
#include <stdlib.h>
#elif defined(__APPLE__)
#include "ide/login_env.h"
#include <stdlib.h>
#include <unistd.h>
#endif

#include <stdio.h>
#include <string.h>

#include <wui_tk/platform.h>
#include <wui_tk/ui.h>

#ifdef __APPLE__
enum { SHELL_TIMEOUT_MS = 3000 };

/* Finder and the Dock start an app in "/" with a minimal PATH and no locale. Language servers,
 * debuggers, and the integrated terminal need the values of a terminal session. */
static void complete_environment(void)
{
    /* launchd is the parent of such an app. Terminals set TERM. */
    if (getppid() != 1 || getenv("TERM")) return;

    const char *home = getenv("HOME"), *shell = getenv("SHELL");
    char cwd[2];
    if (home && getcwd(cwd, sizeof(cwd))) (void)chdir(home);
    if (!getenv("LC_ALL") && !getenv("LC_CTYPE") && !getenv("LANG")) {
        char locale[64];
        wui_tk_platform_locale_default(locale, sizeof(locale));
        setenv("LANG", locale, 1);
    }
    wsap_login_env_read_path(shell && *shell ? shell : "/bin/zsh", SHELL_TIMEOUT_MS);
}
#endif

static int run_editor(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--version")) {
        puts("wsap_editor " WSAP_EDITOR_VERSION);
        return 0;
    }
#ifdef __APPLE__
    complete_environment();
#endif

    wui_tk_app_identity identity;
    if (wui_tk_app_identity_init(&identity, "wsap_editor")) {
        wui_tk_app_identity_set_current(&identity);
    }
    int status = wsap_app_run(argc, argv);
    wui_tk_ui_shutdown();
    wui_tk_app_identity_set_current(NULL);
    return status;
}

#ifdef _WIN32
/* Explorer supplies the Windows profile directories. Honor explicit overrides
 * and normalize separators before the editor starts its worker threads. */
static void profile_path(const char *name, const char *fallback)
{
    const char *path = getenv(name);
    if (!path || !*path) path = getenv(fallback);
    if (!path || !*path) return;
    char *copy = _strdup(path);
    if (copy) _putenv_s(name, wsap_forward_slashes(copy));
    free(copy);
}

/* Uses the original Unicode command line, including paths from Explorer. */
int wmain(int argc, wchar_t **args)
{
    profile_path("HOME", "USERPROFILE");
    profile_path("XDG_CONFIG_HOME", "APPDATA");
    profile_path("XDG_DATA_HOME", "LOCALAPPDATA");
    char **argv = calloc((size_t)argc + 1, sizeof(*argv));
    if (!argv) return 1;
    int count = 0;
    for (; count < argc; ++count) {
        argv[count] = wsap_forward_slashes(wsap_utf8(args[count]));
        if (!argv[count]) break;
    }
    int status = count == argc ? run_editor(argc, argv) : 1;
    while (count) free(argv[--count]);
    free(argv);
    return status;
}
#else
/* Launches the editor with the platform command line. */
int main(int argc, char **argv)
{
    return run_editor(argc, argv);
}
#endif
