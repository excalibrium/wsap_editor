project(
    'wsap_editor',
    'c',
    version: '0.5.0',
    license: 'MIT',
    license_files: 'LICENSE',
    meson_version: '>=1.6.0',
    default_options: [
        'c_std=c23',
        'buildtype=release',
        'b_lto=false',
        'b_ndebug=false',
        'warning_level=2',
    ],
)

cc = meson.get_compiler('c')
system = host_machine.system()

add_project_arguments(
    cc.get_supported_arguments(
        '-Werror=implicit-function-declaration',
        '-Werror=incompatible-pointer-types',
        '-Werror=return-type',
        '-ffunction-sections',
        '-fdata-sections',
    ),
    language: 'c',
)
add_project_link_arguments(
    cc.get_supported_link_arguments('-Wl,--gc-sections'),
    language: 'c',
)

asset_defines = [
    '-DWSAP_EDITOR_DATADIR="' + (get_option('prefix') / get_option('datadir') / 'wsap_editor') + '"',
]
dev_assets_arg = '-DWSAP_EDITOR_DEV_ASSETS_DIR="' + (meson.project_source_root() / 'assets') + '"'
if get_option('dev_paths')
    asset_defines += [dev_assets_arg]
endif
add_project_arguments(asset_defines, language: 'c')

m_dep = cc.find_library('m', required: false)
dl_dep = cc.find_library('dl', required: system == 'linux')
util_dep = cc.find_library('util', required: false)
thread_dep = dependency('threads')
yyjson_dep = dependency('yyjson')
md4c_dep = dependency('md4c')
archive_dep = dependency('libarchive', required: false)
# Homebrew keeps libarchive out of the default pkg-config search path.
if system == 'darwin' and not archive_dep.found()
    brew = find_program('brew', required: false)
    if brew.found()
        prefix = run_command(brew, '--prefix', 'libarchive', check: false).stdout().strip()
        if prefix != '' and import('fs').is_file(prefix / 'include/archive.h')
            archive_dep = declare_dependency(
                include_directories: include_directories(prefix / 'include'),
                dependencies: cc.find_library('archive', dirs: prefix / 'lib'),
            )
        endif
    endif
endif
pcre2_dep = dependency('libpcre2-8', required: get_option('pcre2'))
git2_dep = dependency('libgit2', required: get_option('git'))
png_dep = dependency('libpng', required: false)
jpeg_dep = dependency('libjpeg', required: false)
webp_dep = dependency('libwebp', required: false)
rsvg_dep = dependency('librsvg-2.0', required: get_option('rsvg'))
cairo_dep = dependency('cairo', required: get_option('rsvg'))

ts_dep = dependency('tree-sitter', required: get_option('tree_sitter'))
ts_c_dep = dependency('tree-sitter-c', required: false)
ts_lua_dep = dependency('tree-sitter-lua', required: false)
ts_md_dep = dependency('tree-sitter-markdown', required: false)
ts_query_dep = dependency('tree-sitter-query', required: false)
ts_vimdoc_dep = dependency('tree-sitter-vimdoc', required: false)

feature_deps = [m_dep, dl_dep, thread_dep, yyjson_dep, md4c_dep]
feature_defines = []
if system == 'darwin'
    feature_deps += [dependency('appleframeworks', modules: ['CoreFoundation', 'CoreServices'])]
endif

if pcre2_dep.found()
    feature_defines += ['-DWSAP_HAS_PCRE2=1']
    feature_deps += [pcre2_dep]
endif
if archive_dep.found()
    feature_defines += ['-DWSAP_HAS_LIBARCHIVE=1']
    feature_deps += [archive_dep]
endif
if git2_dep.found()
    feature_defines += ['-DWSAP_HAS_LIBGIT2=1']
    feature_deps += [git2_dep]
endif
if ts_dep.found()
    feature_defines += ['-DWSAP_HAS_TREE_SITTER=1']
    feature_deps += [ts_dep]
    if ts_c_dep.found()
        feature_defines += ['-DWSAP_HAS_TS_C=1']
        feature_deps += [ts_c_dep]
    endif
    if ts_lua_dep.found()
        feature_defines += ['-DWSAP_HAS_TS_LUA=1']
        feature_deps += [ts_lua_dep]
    endif
    if ts_md_dep.found()
        feature_defines += ['-DWSAP_HAS_TS_MARKDOWN=1']
        feature_deps += [ts_md_dep]
    endif
    if ts_query_dep.found()
        feature_defines += ['-DWSAP_HAS_TS_QUERY=1']
        feature_deps += [ts_query_dep]
    endif
    if ts_vimdoc_dep.found()
        feature_defines += ['-DWSAP_HAS_TS_VIMDOC=1']
        feature_deps += [ts_vimdoc_dep]
    endif
endif
if png_dep.found()
    feature_defines += ['-DWSAP_HAS_LIBPNG=1']
    feature_deps += [png_dep]
endif
if jpeg_dep.found()
    feature_defines += ['-DWSAP_HAS_LIBJPEG=1']
    feature_deps += [jpeg_dep]
endif
if webp_dep.found()
    feature_defines += ['-DWSAP_HAS_LIBWEBP=1']
    feature_deps += [webp_dep]
endif
has_rsvg = rsvg_dep.found() and cairo_dep.found()
use_appkit_icons = system == 'darwin' and not has_rsvg
if has_rsvg
    feature_defines += ['-DWSAP_HAS_RSVG=1']
    feature_deps += [rsvg_dep, cairo_dep]
endif
add_project_arguments(feature_defines, language: 'c')

# wui_tk declares the same enabled_renderers option with yield: true, so the
# toolkit inherits this project's value and follows reconfiguration.
wui_tk_options = [
    'tests=false',
    'host_sdl3=disabled',
    'host_yasl=enabled',
    'json=enabled',
    'accessibility=disabled',
    'cell_grid=enabled',
    'yasl:default_library=static',
    'yasl:install=false',
    'yasl:tests=false',
    'yasl:examples=false',
]
wui_tk_sub = subproject('wui_tk', version: '>=0.6.0', default_options: wui_tk_options)
if wui_tk_sub.get_variable('enabled_renderers', ['']) != get_option('enabled_renderers')
    error('wui_tk enabled_renderers does not match enabled_renderers=' + ','.join(get_option('enabled_renderers')) + '. Refresh the downloaded wui_tk subproject, or remove an explicit conflicting -Dwui_tk:enabled_renderers override.')
endif
wui_tk_base_dep = dependency('wui_tk-base')
wui_tk_scene_dep = dependency('wui_tk-scene')
wui_tk_font_dep = dependency('wui_tk-font')
wui_tk_render_dep = dependency('wui_tk-render')
wui_tk_ui_dep = dependency('wui_tk-ui')
wui_tk_host_yasl_dep = dependency('wui_tk-host-yasl')
yasl_dep = dependency('yasl')

vtcore_options = [
    'default_library=static',
    'tests=false',
]
if system == 'darwin'
    # wsap_vtcore enables LTO by default. On macOS the C compiler (Apple
    # clang) can differ from the clang/libLTO driving the link (for example
    # Homebrew LLVM), and Apple clang's __chkstk_darwin bitcode is rejected
    # by newer upstream libLTO. b_lto covers the direct symlink layout and
    # term:b_lto the wrapped bridge; keep both native on Darwin.
    vtcore_options += ['b_lto=false', 'term:b_lto=false']
endif
vtcore_sub = subproject('wsap_vtcore', default_options: vtcore_options)
vtcore_dep = dependency('wsap_vtcore')

has_cpu_render = wui_tk_sub.get_variable('has_cpu_render')
has_metal = wui_tk_sub.get_variable('has_metal')
has_vulkan = wui_tk_sub.get_variable('has_vulkan')
if has_vulkan
    vulkan_dep = dependency('vulkan', version: '>=1.3.0')
endif

core_deps = [m_dep, dl_dep, thread_dep]
ui_deps = [
    wui_tk_base_dep,
    wui_tk_scene_dep,
    wui_tk_font_dep,
    wui_tk_render_dep,
    wui_tk_ui_dep,
    wui_tk_host_yasl_dep,
    yasl_dep,
    vtcore_dep,
    util_dep,
] + feature_deps

if has_vulkan
    ui_deps += [vulkan_dep]
endif
if system == 'darwin'
    add_languages('objc', native: false)
    ui_deps += [dependency('appleframeworks', modules: ['AppKit', 'CoreGraphics'])]
endif

subdir('assets/icons')
subdir('src')
if get_option('tests')
    subdir('tests')
endif

install_subdir('assets/keymaps', install_dir: get_option('datadir') / 'wsap_editor')
install_data('assets/icons/LICENSE', 'assets/icons/NOTICE.md',
             install_dir: get_option('datadir') / 'wsap_editor' / 'icons')

summary({
    'wui_tk': true,
    'YASL': true,
    'CPU render': has_cpu_render,
    'Metal': has_metal,
    'Vulkan': has_vulkan,
    'wsap_vtcore': true,
    'yyjson': yyjson_dep.found(),
    'md4c': md4c_dep.found(),
    'libarchive': archive_dep.found(),
    'PCRE2': pcre2_dep.found(),
    'libgit2': git2_dep.found(),
    'tree-sitter': ts_dep.found(),
    'libpng': png_dep.found(),
    'libjpeg': jpeg_dep.found(),
    'libwebp': webp_dep.found(),
    'librsvg': has_rsvg,
}, section: 'wsap_editor', bool_yn: true)
