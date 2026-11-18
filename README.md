# wsap_editor

A small code editor. It builds on the WSAP UI framework and the YASL window
system. It is not a terminal.

The editor document model and the editor viewport widget live in this
repository. The window, render, and widget layer come from the WSAP framework.

## Build

The build needs the WSAP framework SDK. Install the SDK to a staging prefix
first. The framework repository is a separate checkout.

```sh
cd wsap_term
meson setup build -Dframework=true -Dtests=false -Dbenchmarks=false
meson install -C build --destdir /tmp/wsap-sdk
```

Point pkg-config at the staging prefix:

```sh
export PKG_CONFIG_PATH=/tmp/wsap-sdk/usr/local/lib/pkgconfig
export PKG_CONFIG_SYSROOT_DIR=/tmp/wsap-sdk
```

Then build this repository:

```sh
meson setup build
ninja -C build
meson test -C build
```

Install the binary to a staging prefix:

```sh
meson install -C build --destdir /tmp/wsap-editor-prefix
```

The binary is `build/src/app/wsap_editor`.

## Run

```sh
wsap_editor [OPTIONS] FILE[:LINE[:COL]]...
```

Examples:

```sh
wsap_editor src/app/main.c
wsap_editor src/app/main.c:40:5
```

Options:

- `--debug-socket PATH` listens for debug commands on a Unix socket.
- `--width N` sets the window width. The default is 1100.
- `--height N` sets the window height. The default is 760.

Keys:

- `Page Up` and `Page Down` scroll one page.
- `Up` and `Down` scroll one line.
- `Home` and `End` go to the first and last line.
- `Ctrl+Q` quits.

The mouse wheel scrolls the view.

The app opens the first file path. It ignores more paths for now. It has no tab
bar, no LSP, no Git view, and no tree view.

## Debug

Start the app with a debug socket:

```sh
wsap_editor --debug-socket /tmp/wsap-editor.sock FILE
```

Then use the WSAP debug client:

```sh
cd wsap_term
scripts/wsap-debug -s /tmp/wsap-editor.sock tree
scripts/wsap-debug -s /tmp/wsap-editor.sock screenshot /tmp/wsap-editor.png
scripts/wsap-debug -s /tmp/wsap-editor.sock scroll 40
```

The `tree` command writes the widget tree as JSON. The `screenshot` command
writes the last frame as a PNG file. The `scroll` command is local to this app.
It moves the first visible line and returns the new line number.

## Framework boundary

The installed SDK has the UI toolkit, paint, font, render, editor document
model, and editor view packages. The window UI binding stays private. In
particular, `src/ui/yasl/client.h` and the symbol `window_ui_mount` are not in
the installed header set. This app therefore hosts the editor widget with the
public `ui_surface` API and the public YASL surface API. It does not copy or
patch framework sources.

The debug server is local to the app. It uses the public `ui_debug_write_tree`
function and the public PNG writer.

## Layout

```text
src/app/          app shell, argument parsing, debug socket
src/editor/       editor document model from the framework
src/editor_view/  editor viewport widget from the framework
tests/editor/     document model tests
```

## License

MIT. The copyright holder is Berke Güzel.
