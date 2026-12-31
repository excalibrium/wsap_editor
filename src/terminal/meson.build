terminal_src = files(
    system == 'windows' ? 'pty/win32.c' : 'pty/posix.c',
    'terminal.c',
)

terminal_lib = static_library(
    'wsap-editor-terminal',
    terminal_src,
    include_directories: inc,
    implicit_include_directories: false,
    dependencies: [core_deps, vtcore_dep, util_dep],
)
