app_sources = files('main.c')
app_link_args = []
if system == 'windows'
    win = import('windows')
    rc = configure_file(
        input: '../../assets/windows/wsap_editor.rc.in',
        output: 'wsap_editor.rc',
        configuration: {
            'VERSION': meson.project_version(),
            'NUMERIC_VERSION': meson.project_version().replace('.', ','),
        },
    )
    app_sources += win.compile_resources(rc,
        include_directories: include_directories('../../assets/windows'),
        depend_files: files('../../assets/windows/wsap_editor.ico'),
    )
    app_link_args += ['/ENTRY:wmainCRTStartup']
endif

wsap_editor_exe = executable(
    'wsap_editor',
    app_sources,
    win_subsystem: 'windows',
    link_args: app_link_args,
    c_args: ['-DWSAP_EDITOR_VERSION="' + meson.project_version() + '"'],
    include_directories: inc,
    dependencies: ui_deps,
    link_with: [ui_lib, ide_lib, terminal_lib, editor_lib],
    install: true,
)
