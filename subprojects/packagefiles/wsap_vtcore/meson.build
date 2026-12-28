# The upstream repository contains both the terminal app and its standalone core.
# Keep this bridge free of terminal application options.
project('wsap_vtcore_bridge', 'c', meson_version: '>=1.6.0')
subproject('term', default_options: [
    'default_library=static',
    'tests=' + get_option('tests').to_string(),
])
