#include "app/app.h"

#include "ui/ui.h"

int main(int argc, char **argv)
{
    struct app *app = app_create(argc, argv);
    if (!app)
        return 0;
    int result = app_run(app);
    app_destroy(app);
    ui_shutdown();
    return result;
}
