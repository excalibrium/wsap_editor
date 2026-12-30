# Development and testing

## Source layout

| Path | Responsibility |
|---|---|
| `assets/keymaps/`, `tools/gen_actions.py` | Source keymaps and generated action registry |
| `assets/ui/editor.css`, `src/ui/theme.c` | Embedded screen styles and runtime theme colors |
| `src/editor/` | Documents, undo, encoding, journals, multiple cursors, and syntax |
| `src/ide/` | Project services, search, Git, LSP, DAP, tasks, settings, and snippet import |
| `src/terminal/` | PTY and terminal core integration |
| `src/ui/` | Window chrome, editor and terminal views, panels, modals, workspace, and action dispatch |
| `tests/` | Model, service, terminal, and UI tests |

## Sanitizer builds

Build and test from `wsap_editor` with AddressSanitizer and UndefinedBehaviorSanitizer:

```sh
meson setup build-asan --wrap-mode=nodownload -Dbuildtype=debug -Db_sanitize=address,undefined
meson compile -C build-asan
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 meson test -C build-asan --print-errorlogs
```

Test fixtures use `TMPDIR` or the build working directory. Unset `LD_PRELOAD` before running AddressSanitizer when the shell preloads another library.

## Headless Wayland GUI verification

Run GUI checks in an isolated headless Wayland session with private `HOME`, `XDG_RUNTIME_DIR`, `XDG_CONFIG_HOME`, `XDG_CACHE_HOME`, and `XDG_DATA_HOME` directories. Clear inherited display and session environment variables before starting the compositor. Use Sway with the headless backend and Pixman for CPU checks, or Weston with the GL renderer for Vulkan checks. Set `WSAP_DEBUG_GPU=1` to confirm the active renderer instead of assuming Vulkan initialization succeeded.
