# wsap_editor

Local code editor built on `wui_tk`, `yasl`, and `wsap_vtcore`.

The editor keeps the core document model under `src/editor/` and implements Zed-style editing, navigation, project search, Git, integrated terminal, LSP, DAP, tasks, viewers, settings, and keymap workflows with local engines only. Cloud and proprietary Zed services (agent, collaboration, edit predictions, onboarding, skill creator, remote projects, and AI commit generation) are excluded.

## Action parity

`tools/gen_actions.py` generates `src/ide/actions.h`, `src/ide/actions_table.inc`, and `assets/keymaps/ide_manifest.json` from the verbatim Zed keymaps in `assets/keymaps/default-{linux,macos,windows}.json`.

| Set | Count | Notes |
|---|---|---|
| Union of upstream Zed keymap actions | 602 | Combined across Linux, macOS, and Windows keymaps |
| Implemented local IDE actions | 509 | Exhaustively handled in `wsap_dispatch_action()` with `-Wswitch-enum -Wshadow -Werror` |
| Excluded cloud or proprietary actions | 93 | Retained in the excluded table so upstream keymaps parse with zero unknown actions |

Default bindings select `default-linux.json` on Linux (827 bindings, 148 skipped), `default-macos.json` on macOS (818 bindings, 153 skipped), and `default-windows.json` on Windows (770 bindings, 146 skipped). User overrides are read from the XDG configuration directory.

## Dependencies

| Dependency | Role | Status in build |
|---|---|---|
| `wui_tk` | Retained widget toolkit, CSS theming, font metrics, and CPU scene renderer | Subproject (`subprojects/wui_tk.wrap`, pinned to `11ca88c9caee8ef566b28ea7d8d5d88b768028b4`) |
| `yasl` | Event loop and Wayland/desktop window host | Subproject via `wui_tk` |
| `wsap_vtcore` | Terminal emulation engine for integrated terminal tabs and dock | Subproject (`subprojects/wsap_vtcore`) |
| `yyjson` | JSON parsing for settings, keymaps, tasks, DAP, LSP, and notebooks | Optional |
| `libpcre2-8` | Regex buffer and project search | Optional |
| `libgit2` | Status, diffs, staging, commits, branches, stashes, worktrees, and commit graph | Optional |
| `tree-sitter` | Syntax parsing for C, Lua, Markdown, Query, and Vimdoc (plus built-in lexer fallback for 22 languages) | Optional |
| `libpng`, `libjpeg`, `libwebp`, `librsvg-2.0`, `cairo` | Raster and SVG image viewer decoding | Optional |

## Build and test

```sh
meson setup build -Dwui_tk:accessibility=disabled
ninja -C build
meson test -C build --print-errorlogs
```

The binary is `build/src/app/wsap_editor`. All 21 tests cover the editor model, multi-cursor engine, syntax engine, keymap parsing and action coverage, search, project tree, Git, tasks, viewers, PTY/vtcore terminal integration, and exhaustive UI action dispatch.

To run the test suite with AddressSanitizer and UndefinedBehaviorSanitizer in an isolated scratch directory:

```sh
meson setup .scratch/wsap-editor-asan . -Db_sanitize=address,undefined -Dbuildtype=debug -Dwui_tk:accessibility=disabled
ninja -C .scratch/wsap-editor-asan
UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 meson test -C .scratch/wsap-editor-asan --print-errorlogs
```

## Run

```sh
build/src/app/wsap_editor [OPTIONS] [FILE[:LINE[:COL]]...]
```

| Option | Default | Behavior |
|---|---|---|
| `--width N` | `1280` | Sets initial window width in pixels (minimum `320`) |
| `--height N` | `800` | Sets initial window height in pixels (minimum `240`) |
| `--dir PATH` | none | Opens `PATH` as the workspace folder, Git repo, task root, and DAP config root |
| `--debug-socket PATH` | none | Starts the `wui_tk` UI inspector Unix socket at `PATH` |
| `FILE[:LINE[:COL]]` | Welcome tab | Opens each file and jumps to the 1-based line and column when supplied |

## Layout

| Path | Responsibility |
|---|---|
| `assets/keymaps/` | Verbatim Zed keymaps and generated IDE action manifest |
| `tools/gen_actions.py` | Action enum, table, and manifest generator |
| `src/editor/` | Document model, pieces, undo, encoding, journal, largefile, multi-cursor, and syntax engines |
| `src/ide/` | Action registry, keymap engine, settings, PCRE2 search, project tree, Git, LSP, DAP, tasks, and viewer parsers |
| `src/terminal/` | POSIX PTY manager and `wsap_vtcore` session wrapper |
| `src/ui/` | Themes, editor view, terminal view, viewer widgets, panels, modals, workspace, dispatch, and app host |
| `src/app/` | `main()` entry point |
| `tests/` | Unit, integration, action coverage, and dispatch test suites |

## Headless Sway verification

Run GUI checks inside an isolated headless Sway session (`WLR_BACKENDS=headless`, `WLR_LIBINPUT_NO_DEVICES=1`, `WLR_RENDERER=pixman`) with `XDG_RUNTIME_DIR`, `XDG_CONFIG_HOME`, `XDG_DATA_HOME`, `XDG_CACHE_HOME`, and `HOME` pointed at a per-task scratch directory and with `DISPLAY`, `WAYLAND_DISPLAY`, `SWAYSOCK`, `DBUS_SESSION_BUS_ADDRESS`, `PIPEWIRE_*`, and `PULSE_*` unset so the user's desktop, XDG directories, and PipeWire session remain untouched.

## License

MIT. Copyright (c) Berke Güzel.
