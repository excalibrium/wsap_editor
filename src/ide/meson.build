ide_src = files(
    'actions.c',
    'config_file.c',
    'dap.c',
    'diff.c',
    'git.c',
    'icon_pack.c',
    'keymap.c',
    'lsp.c',
    'lsp_config.c',
    'project.c',
    'rich_text.c',
    'search.c',
    'settings.c',
    'snippets.c',
    'subprocess.c',
    'symbol_index.c',
    'tasks.c',
    'viewers.c',
    'watcher.c',
)

if system != 'windows'
    ide_src += files('process_posix.c')
endif

default_keymap = {
    'darwin': 'default-macos.json',
    'windows': 'default-windows.json',
}.get(system, 'default-linux.json')
keymap_header = custom_target(
    'wsap-editor-default-keymap',
    input: '../../assets/keymaps' / default_keymap,
    output: 'default_keymap.h',
    command: embed_text + ['WSAP_DEFAULT_KEYMAP', '@INPUT@', '@OUTPUT@'],
)

editor_shortcuts_header = custom_target(
    'wsap-editor-shortcuts',
    input: '../../assets/keymaps/editor-shortcuts.json',
    output: 'editor_shortcuts.h',
    command: embed_text + ['WSAP_EDITOR_SHORTCUTS', '@INPUT@', '@OUTPUT@'],
)

ide_lib = static_library(
    'wsap-editor-ide',
    ide_src + [keymap_header, editor_shortcuts_header],
    c_args: ['-DWSAP_DEFAULT_KEYMAP_FILE="' + default_keymap + '"'],
    include_directories: inc,
    dependencies: feature_deps,
    link_with: editor_lib,
)
