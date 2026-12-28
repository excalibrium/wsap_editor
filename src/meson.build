inc = include_directories('.')

# The toolkit's CSS embedder copies bytes to a NUL-terminated C array.
embed_text = [
    wui_tk_sub.get_variable('python'),
    meson.project_source_root() / 'subprojects' / 'wui_tk' / 'tools' / 'embed_css.py',
]

subdir('editor')
subdir('ide')
subdir('terminal')
subdir('ui')
subdir('app')
