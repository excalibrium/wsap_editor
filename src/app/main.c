#include "ui/app.h"

#include <stdio.h>
#include <string.h>

#include <wui_tk/platform.h>
#include <wui_tk/ui.h>

int main(int argc, char **argv)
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
