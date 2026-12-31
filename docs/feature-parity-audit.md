# Local editor feature audit

## Action registry scope

`tools/gen_actions.py` combines the bundled Linux, macOS, and Windows keymaps. The registry contains 553 local actions—509 from those keymaps and 44 editor-specific actions—and excludes 93 cloud and collaboration names. `tests/ide/action_coverage_test.c` validates the registry and parses all three keymaps, and `tests/ui/dispatch_test.c` exercises dispatch. Those tests verify keymap parsing and dispatch rather than behavioral parity with Zed or VS Code or cross-platform runtime execution.

## Workflows with regression coverage

| Workflow | Verified behavior | Evidence |
|---|---|---|
| `lsp_command_selector::ToggleArgumentsFocus` | Switches focus between commands and arguments; Rename accepts typed text; Workspace Symbols populates the local project picker; Restart replaces the active server in the pool | `tests/ui/lsp_commands_test.c` |
| Git, Outline, and Settings | Git tracks the selected path, staging side, and per-worktree commit draft; Outline preserves collapsed symbols per source tab; Settings and Keymap preserve navigation and focus across layout changes | `tests/ui/panels_test.c`, `tests/ui/navigation_test.c`, `tests/ui/settings_test.c` |
| Layout and session restore | Nested splits preserve proportions; dock dragging, tab moves, and session restore preserve selected content where available | `tests/ui/chrome_test.c`, `tests/ui/dnd_test.c`, `tests/ui/panes_test.c` |
| `workspace::SaveAll` | Skips clean tabs, prompts for each untitled document, and formats dirty named files sequentially; formatting timeouts fall back to saving unformatted; canceling stops remaining saves without reverting earlier saves | `tests/ui/save_test.c` |
| Semantic document highlights | Uses `textDocument/documentHighlight` when supported, converts UTF-16 ranges, and rejects stale replies; local identifier matching remains available without a language server | `tests/ide/lsp_test.c`, `src/ui/workspace.c` |
| Find and project search | Retains a separate Find query per pane; project search covers open roots and unsaved documents; Replace rejects changed files and stale results; Cancel stops without blocking on the worker | `tests/ide/search_test.c`, `tests/ui/buffer_search_test.c`, `tests/ui/project_search_test.c` |
| Local extensions | Imports [declarative snippets](vsix.md) from local `.vsix` files with language filtering, edit-tracked tabstops, and undo/redo exit; icon themes use a separate installer | `tests/ide/snippets_test.c`, `tests/ui/snippet_test.c`, `tests/ide/icon_pack_test.c` |
| Window controls | Applies the negotiated decoration mode, adapts the title bar to narrow windows, uses rounded corners on floating Wayland windows, and preserves accessible control labels | `tests/ui/chrome_test.c`, `src/ui/chrome.c` |

## Known differences

| Action or feature | Limitation |
|---|---|
| `editor::OpenSelectionsInMultibuffer`, `ExpandExcerpts`, `OpenExcerpts`, `OpenExcerptsSplit` | Selection copy and Git hunk views do not maintain live excerpts linked to source documents |
| `workspace::NewWindow` | Spawns an independent process via Linux `/proc/self/exe` without shared editing sessions or cross-process tab dragging |
| `zed::Hide`, `zed::HideOthers` | Request window minimization rather than macOS application hiding |
| `zed::Extensions` | Supports declarative local data formats and local tooling rather than a general extension host; no JavaScript activation, snippet marketplace client, or arbitrary extension commands |
| Workspace symbols | Combines the active document and local project index without querying LSP `workspace/symbol` |
| Cloud services | Collaboration, hosted agents, edit predictions, and remote projects are not implemented |

## Follow-up checks

| Area | Remaining work |
|---|---|
| Project trust | Add a UI for trusted worktrees and separate trust checks from extension installation |
| Document history and recovery | Expose the backend branching undo tree, journal replay, and large-file viewport controls in the UI |
| Icon themes | Add a UI control to remove installed icon packs |
| Debugger and settings | Verify paused hover evaluation against a live debug adapter and test the Soft Wrap toggle interactively |
| Platforms | Verify X11 window-manager interactions and macOS native controls |

## Related

- [Development and testing](development.md)
- [Find All References](find-references-behavior.md)
