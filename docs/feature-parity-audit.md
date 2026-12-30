# Local editor feature audit

**Reviewed:** 2026-12-28 on Linux. This audit covers local editing workflows, not an exhaustive comparison with every Zed or VS Code release.

## Action registry scope

`tools/gen_actions.py` combines the bundled Linux, macOS, and Windows keymaps. The registry contains 509 local actions from those keymaps and 12 editor-specific actions, and excludes 93 other names. `tests/ide/action_coverage_test.c` checks the registry and parses all three keymaps. `tests/ui/dispatch_test.c` exercises dispatch. Neither check proves that an action reproduces Zed or VS Code behavior or that `wsap_editor` runs on every platform represented by a keymap.

The earlier audit classified seven actions as no-ops and ten as partial. Those seven actions now change state, and Save All now saves dirty background tabs and prompts for untitled tabs. The workflow table describes the updated behavior instead of extrapolating an implementation percentage from the dispatcher.

## Workflows with regression coverage

| Workflow | Current behavior | Evidence |
|---|---|---|
| `lsp_command_selector::ToggleArgumentsFocus` | Command selector switches focus between commands and arguments. Rename accepts typed text. Workspace Symbols populates the local project picker. Restart replaces the active server in the pool. | `tests/ui/lsp_commands_test.c` |
| Git, Outline, and Settings | Git tracks the selected path and staging side and retains a commit draft per worktree. Outline retains collapsed symbols with their source tab. Settings and Keymap retain navigation and focus through layout changes. | `tests/ui/panels_test.c`, `tests/ui/navigation_test.c`, `tests/ui/settings_test.c` |
| Layout and session restore | Nested splits retain their proportions. Dragging docks, moving tabs, and restoring sessions preserve the selected content where available. | `tests/ui/chrome_test.c`, `tests/ui/dnd_test.c`, `tests/ui/panes_test.c` |
| `workspace::SaveAll` | Save All skips clean tabs, prompts for each untitled file, and formats dirty named tabs in sequence. A formatting timeout falls back to saving without edits. Canceling stops the operation without reverting previously saved files. | `tests/ui/save_test.c` |
| Semantic document highlights | Document highlights use `textDocument/documentHighlight` when supported, convert UTF-16 ranges, and reject stale replies. Local identifier matching remains available without a language server. | `tests/ide/lsp_test.c`, `src/ui/workspace.c` |
| Find and project search | Each pane retains a separate Find query. Project search covers open roots and unsaved documents. Replace checks for changed files and outdated results. Cancel requests cancellation without waiting for the worker. | `tests/ide/search_test.c`, `tests/ui/buffer_search_test.c`, `tests/ui/project_search_test.c` |
| Local extensions | The snippet importer reads [declarative snippets](vsix.md) from a local VSIX archive. The picker filters by language. Edits update tabstops, and undo or redo ends snippet mode. Icon themes use a separate installer. | `tests/ide/snippets_test.c`, `tests/ui/snippet_test.c`, `tests/ide/icon_pack_test.c` |
| Window controls | Window chrome uses the negotiated decoration mode. The title bar adapts to narrow windows. Floating Wayland windows use rounded corners, and window controls retain accessible labels. | `tests/ui/chrome_test.c`, `src/ui/chrome.c` |

## Known differences

| Action or feature | Limitation |
|---|---|
| `editor::OpenSelectionsInMultibuffer`, `ExpandExcerpts`, `OpenExcerpts`, `OpenExcerptsSplit` | The selection copy and Git hunk views do not maintain live excerpts linked to their source documents. |
| `workspace::NewWindow` | `workspace::NewWindow` starts another process using Linux `/proc/self/exe`. Windows do not share an editing session or support dragging tabs between processes. |
| `zed::Hide`, `zed::HideOthers` | Both actions request window minimization. Neither action implements macOS application hiding. |
| `zed::Extensions` | The extensions panel supports selected data formats and local tooling rather than a general extension host. It does not support JavaScript activation, a snippet marketplace client, or arbitrary extension commands. |
| Workspace symbols | The picker combines the active buffer and the local project index without calling the language server `workspace/symbol` method. |
| Cloud services | Collaboration, hosted agents, edit predictions, remote projects, and other excluded services fall outside this local comparison. |

## Follow-up checks

| Area | Remaining work |
|---|---|
| Project trust | Provide a UI for adding trusted worktrees. Separate the trust check from extension installation. |
| Document history and recovery | Expose the branching undo tree, journal replay, and large-file viewport behavior in the UI. Backend APIs alone do not establish UI support. |
| Icon themes | Expose removal of installed icon packs in the UI. |
| Debugger and settings | Exercise paused hover evaluation against a live debug adapter and verify the Soft Wrap switch interactively. A rendered toolbar does not verify a debugger session. |
| Platforms | Verify live X11 window-manager gestures and macOS native controls separately. Wayland checks do not establish either result. |

See the [build and verification instructions](development.md) and the [reference search contract](find-references-behavior.md).
