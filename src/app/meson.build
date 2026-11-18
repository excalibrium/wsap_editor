app_src = files(
    'app.c',
    'debug.c',
    'main.c',
)

wsap_editor = executable(
    'wsap_editor',
    app_src,
    link_with: editor_view_lib,
    include_directories: inc,
    dependencies: framework_deps,
    install: true,
)
