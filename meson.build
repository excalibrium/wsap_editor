project(
    'wsap_editor',
    'c',
    version: '0.1.0',
    license: 'MIT',
    license_files: 'LICENSE',
    meson_version: '>=1.3.0',
    default_options: [
        'c_std=c23',
        'buildtype=release',
        'b_lto=false',
        'b_ndebug=false',
        'warning_level=2',
    ],
)

cc = meson.get_compiler('c')

# The framework SDK comes from pkg-config. This project does not build or
# copy framework sources.
framework_deps = [
    dependency('wsap-ui', static: true),
    dependency('wsap-paint', static: true),
    dependency('wsap-font', static: true),
    dependency('wsap-base', static: true),
    dependency('wsap-render', static: true),
    dependency('yasl', static: true),
    cc.find_library('m', required: false),
    cc.find_library('dl', required: false),
    dependency('threads'),
]

subdir('src')
subdir('tests')

summary({
    'Framework': 'pkg-config',
    'App': true,
}, section: 'wsap_editor')
