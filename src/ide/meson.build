ide_src = files(
    'actions.c',
    'config_file.c',
    'dap.c',
    'debug_config.c',
    'diff.c',
    'git.c',
    'icon_pack.c',
    'js_debug.c',
    'keymap.c',
    'kernel.c',
    'lsp.c',
    'lsp_config.c',
    'problems.c',
    'checker.c',
    'project.c',
    'python.c',
    'pytest.c',
    'rich_text.c',
    'search.c',
    'settings.c',
    'snippets.c',
    'subprocess.c',
    'symbol_index.c',
    'task/launch.c',
    'tasks.c',
    'viewers.c',
    'watcher.c',
)

if use_lunasvg
    ide_src += files('svg.cpp')
endif

if system != 'windows'
    ide_src += files('process_posix.c')
endif
if system == 'darwin'
    ide_src += files('login_env.c')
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

kernel_header = custom_target(
    'wsap-editor-python-kernel',
    input: 'python_kernel.py',
    output: 'python_kernel.h',
    command: embed_text + ['WSAP_PYTHON_KERNEL', '@INPUT@', '@OUTPUT@'],
)

pytest_header = custom_target(
    'wsap-editor-pytest-runner',
    input: 'pytest_runner.py',
    output: 'pytest_runner.h',
    command: embed_text + ['WSAP_PYTEST_RUNNER', '@INPUT@', '@OUTPUT@'],
)

ide_lib = static_library(
    'wsap-editor-ide',
    ide_src + [keymap_header, editor_shortcuts_header, kernel_header, pytest_header],
    override_options: use_lunasvg ? ['cpp_std=c++17', 'cpp_eh=sc'] : [],
    c_args: ['-DWSAP_DEFAULT_KEYMAP_FILE="' + default_keymap + '"'],
    include_directories: inc,
    dependencies: feature_deps,
    link_with: editor_lib,
)
