wsap_editor_exe = executable(
    'wsap_editor',
    files('main.c'),
    c_args: ['-DWSAP_EDITOR_VERSION="' + meson.project_version() + '"'],
    include_directories: inc,
    dependencies: ui_deps,
    link_with: [ui_lib, ide_lib, terminal_lib, editor_lib],
    install: true,
)
