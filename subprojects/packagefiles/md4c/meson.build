# Upstream builds with CMake. The editor needs only the parser, not the HTML
# renderer or the md2html tool.
project('md4c', 'c', version: '0.6.0', license: 'MIT', license_files: 'LICENSE.md',
        meson_version: '>=1.6.0')

md4c_lib = static_library('md4c', 'src/md4c.c')
md4c_dep = declare_dependency(link_with: md4c_lib, include_directories: include_directories('src'))
meson.override_dependency('md4c', md4c_dep)
