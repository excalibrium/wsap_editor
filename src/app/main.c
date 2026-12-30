#include "ui/app.h"
#ifdef _WIN32
#include "platform/win32/utf.h"
#include <stdlib.h>
#endif

#include <stdio.h>
#include <string.h>

#include <wui_tk/platform.h>
#include <wui_tk/ui.h>

static int run_editor(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--version")) {
        puts("wsap_editor " WSAP_EDITOR_VERSION);
        return 0;
    }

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
/* Uses the original Unicode command line, including paths from Explorer. */
int wmain(int argc, wchar_t **args)
{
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
