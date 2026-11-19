# The app shell holds the window, the close policy, and the inspector. A test
# links this library to drive the shell logic without a window.
app_lib = static_library(
    'wsap-editor-app',
    files('app.c', 'debug.c'),
    link_with: [editor_view_lib, shell_lib],
    include_directories: inc,
    dependencies: framework_deps,
)

wsap_editor = executable(
    'wsap_editor',
    'main.c',
    link_with: app_lib,
    include_directories: inc,
    dependencies: framework_deps,
    install: true,
)
