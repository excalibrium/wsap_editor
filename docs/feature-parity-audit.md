# Local editor feature audit

**Reviewed:** 2026-12-28 on Linux. This audit covers local editing workflows, not an exhaustive comparison with every Zed or VS Code release.

## What the action count measures

`tools/gen_actions.py` combines the bundled Linux, macOS, and Windows keymaps. The registry contains 509 local actions and excludes 93 other names. `tests/ide/action_coverage_test.c` checks the registry and parses all three keymaps. `tests/ui/dispatch_test.c` exercises dispatch. Neither check proves that an action reproduces another editor's behavior or that the editor runs on every platform represented by a keymap.

The earlier audit classified seven actions as no-ops and ten as partial. The seven now change state, and Save All now handles background and untitled tabs. The table describes the new behavior instead of extrapolating an implementation percentage from the dispatcher.

## Workflows with regression coverage

| Workflow | Current behavior | Evidence |
|---|---|---|
| `lsp_command_selector::ToggleArgumentsFocus` | Switches focus between commands and arguments. Rename accepts typed text. Workspace Symbols seeds the local project picker. Restart replaces the active server in the pool. | `tests/ui/lsp_commands_test.c` |
| Git, Outline, and Settings | Git tracks the selected path and staging side and keeps a commit draft per worktree. Outline keeps collapsed symbols with their source tab. Settings and Keymap retain navigation and focus through layout changes. | `tests/ui/panels_test.c`, `tests/ui/navigation_test.c`, `tests/ui/settings_test.c` |
| Layout and session restore | Nested splits retain their proportions. Dock drags, tab moves, and session restoration preserve the selected content where available. | `tests/ui/chrome_test.c`, `tests/ui/dnd_test.c`, `tests/ui/panes_test.c` |
| `workspace::SaveAll` | Skips clean tabs, prompts for each untitled file, and formats dirty named tabs in sequence. A formatting timeout falls back to saving without edits. Canceling stops the operation without undoing earlier saves. | `tests/ui/save_test.c` |
| Semantic document highlights | Uses `textDocument/documentHighlight` when supported, converts UTF-16 ranges, and rejects stale replies. Local identifier matching remains available without a server. | `tests/ide/lsp_test.c`, `src/ui/workspace.c` |
| Find and project search | Each pane keeps a separate Find query. Project search covers open roots and unsaved documents. Replace checks for changed files and outdated results. Cancel requests cancellation without waiting for the worker. | `tests/ide/search_test.c`, `tests/ui/buffer_search_test.c`, `tests/ui/project_search_test.c` |
| Local extensions | Reads [declarative snippets](vsix.md) from a local VSIX. The picker filters by language. Edits update tabstops, and undo or redo ends snippet mode. Icon themes use a separate installer. | `tests/ide/snippets_test.c`, `tests/ui/snippet_test.c`, `tests/ide/icon_pack_test.c` |
| Window controls | Uses the negotiated decoration mode. The title bar adapts to narrow windows. Floating Wayland windows use rounded corners, and the window controls retain accessible labels. | `tests/ui/chrome_test.c`, `src/ui/chrome.c` |

## Known differences

| Action or feature | Limitation |
|---|---|
| `editor::OpenSelectionsInMultibuffer`, `ExpandExcerpts`, `OpenExcerpts`, `OpenExcerptsSplit` | The selection copy and Git hunk views do not maintain live excerpts linked to their source documents. |
| `editor::ExpandAllDiffHunks` | Refreshes gutter hunks and reports the count rather than expanding inline diffs. |
| `workspace::NewWindow` | Starts another process using Linux `/proc/self/exe`. Windows do not share an editing session or support dragging tabs between processes. |
| `zed::Hide`, `zed::HideOthers` | Both request window minimization. Neither implements macOS application hiding. |
| `zed::Extensions` | Supports selected data formats and local tooling, not a general extension host. No JavaScript activation, marketplace client for snippets, or arbitrary extension commands. |
| Workspace symbols | The picker combines the active buffer and the local project index. It does not call the language server's `workspace/symbol` method. |
| Cloud services | Collaboration, hosted agents, edit predictions, remote projects, and other excluded services are outside this local comparison. |

## Follow-up checks

| Area | Remaining work |
|---|---|
| Project trust | Provide a UI for adding trusted worktrees. Keep the trust check distinct from extension installation. |
| Document history and recovery | Expose the branching undo tree, journal replay, and large-file viewport behavior in the UI. The existence of backend APIs does not establish UI support. |
| Icon themes | Expose removal of installed icon packs in the UI. |
| Debugger and settings | Exercise paused hover evaluation against a live debug adapter and check the Soft Wrap switch interactively. A rendered toolbar is not a debugger session. |
| Platforms | Verify live X11 window-manager gestures and macOS native controls separately. Wayland checks do not establish either result. |

See the [build and verification instructions](../README.md#development) and the [reference search contract](find-references-behavior.md).
