# Keep the editor's POSIX compatibility headers private to its own targets.
win32_inc = include_directories('include')
win32_lib = static_library(
    'wsap-editor-win32',
    'runtime.c',
    'utf.c',
    'fs.c',
    'child.c',
    'shell.c',
    'pipe.c',
    'socket.c',
    include_directories: [include_directories('../..'), win32_inc],
)
win32_dep = declare_dependency(
    link_with: win32_lib,
    include_directories: win32_inc,
    dependencies: [
        cc.find_library('psapi'), cc.find_library('shell32'), cc.find_library('shlwapi'),
        cc.find_library('ole32'), cc.find_library('uuid'), cc.find_library('ws2_32'),
        cc.find_library('iphlpapi'),
    ],
)
