ide_src = files(
    'actions.c',
    'dap.c',
    'git.c',
    'icon_pack.c',
    'keymap.c',
    'lsp.c',
    'project.c',
    'search.c',
    'settings.c',
    'snippets.c',
    'symbol_index.c',
    'tasks.c',
    'viewers.c',
    'watcher.c',
)

ide_lib = static_library(
    'wsap-editor-ide',
    ide_src,
    include_directories: inc,
    dependencies: feature_deps,
    link_with: editor_lib,
)
