# wsap_editor Feature Parity Audit

**Snapshot:** working tree on top of commit `8ee3ac3` (2026-12-28, post-Wave-4 refresh).

**Scope:** Read-only comparison of `wsap_editor` against daily-driver Zed and VS Code IDE workflows across `src/ui/dispatch.c`, `src/ui/editor_view.*`, `src/ui/workspace.*`, `src/ui/panels.c`, `src/ui/modals.c`, `src/ui/terminal_view.c`, `src/ui/viewer_widgets.c`, `src/ui/app.c`, `src/ide/*.h`, `src/editor/*.h`, and `src/terminal/*.h`.

## Action Dispatch Summary

`src/ide/actions_table.inc` registers 509 mapped actions (`tests/ide/action_coverage_test.c:45` also asserts 93 excluded upstream names). Every mapped action has a `case` branch in `wsap_dispatch_action()` in `src/ui/dispatch.c` (lines 2878–6120), so zero actions fall through to `default`. Waves 1–4 closed every P0 blocker and resolved 68 of the 84 actions flagged in the baseline audit of 2026-12-27 (which recorded 425 implemented, 48 partial, and 36 stubbed actions).

| Classification | Baseline (2026-12-27) | Post-Wave-4 (2026-12-28) | Share | Definition |
|---|---:|---:|---:|---|
| Implemented | 425 | 492 | 96.7% | Executes end-to-end work matching the action intent |
| Partial or degraded | 48 | 10 | 2.0% | Runs real code but omits secondary behavior or substitutes a simpler UX |
| Stubbed, no-op, or toast-only | 36 | 7 | 1.4% | Writes an unread flag or rebuilds a flat list with no collapsible state |
| Total mapped actions | 509 | 509 | 100.0% | Entries in `WSAP_ACTION_TABLE` (`src/ide/actions_table.inc`) |

### Remaining Stubbed or No-Op Actions (7)

| Action Group | Count | Evidence | Current Behavior |
|---|---:|---|---|
| `lsp_command_selector::ToggleArgumentsFocus` | 1 | `src/ui/dispatch.c:4334` | Toggles `ide->lsp_args_focused`, which no modal or list reads |
| `git_panel::CollapseSelectedEntry`, `git_panel::ExpandSelectedEntry` | 2 | `src/ui/dispatch.c:4634-4635` | Rebuilds the left dock with no collapsible tree state |
| `outline_panel::CollapseSelectedEntry`, `outline_panel::ExpandSelectedEntry` | 2 | `src/ui/dispatch.c:5015-5016` | Rebuilds the left dock with no collapsible tree state |
| `settings_editor::CollapseNavEntry`, `settings_editor::ExpandNavEntry` | 2 | `src/ui/dispatch.c:5482-5483` | Rebuilds panes with no collapsible category tree |

### Remaining Partial or Degraded Actions (10)

| Action Group | Count | Evidence | Main Gap |
|---|---:|---|---|
| `editor::OpenSelectionsInMultibuffer`, `ExpandExcerpts`, `OpenExcerpts`, `OpenExcerptsSplit` | 4 | `src/ui/dispatch.c:4013-4025` | Copies selections into a plain buffer or refreshes git hunks instead of creating a live multibuffer |
| `editor::ExpandAllDiffHunks` | 1 | `src/ui/dispatch.c:3796` | Refreshes gutter diff hunks and displays a count toast rather than expanding inline hunks |
| `workspace::SaveAll` | 1 | `src/ui/workspace.c:2664-2690` | Formats only the active tab on save; writes background named tabs without formatting and skips untitled tabs |
| `workspace::NewWindow` | 1 | `src/ui/dispatch.c:2274-2283, 5931-5937` | Forks a separate OS process via `/proc/self/exe` with no shared IPC or cross-window tab dragging |
| `zed::Extensions` | 1 | `src/ui/dispatch.c:6092`, `src/ui/modals.c` | Opens a local Extensions modal (icon packs, language servers, built-in grammars) with no remote marketplace |
| `zed::Hide`, `zed::HideOthers` | 2 | `src/ui/dispatch.c:6107-6108` | Aliases both actions to `YASL_REQUEST_MINIMIZE` |

## Newly Wired Subsystems (Waves 1–4)

Waves 1–4 wired the previously dormant editor, IDE, and terminal APIs into `src/ui/` and added `src/ide/watcher.*`, `src/editor/vim.*`, branching undo storage in `src/editor/undo.*`, async project search, async git operations, and a persistent Python notebook kernel.

| Module | Newly Wired Symbols / Features | UI Evidence |
|---|---|---|
| `src/ide/lsp.h` / `lsp.c` | `wsap_lsp_did_close`, `wsap_lsp_shutdown`, `wsap_lsp_prepare_rename`, `wsap_lsp_supports_prepare_rename`, `wsap_lsp_document_symbol`, `wsap_lsp_call_hierarchy_incoming`/`outgoing`, `wsap_lsp_inlay_hint`, `wsap_lsp_folding_range`, incremental `didChange` (`text_sync_kind == 2`), `filter_text`/`text_edit` completion items, concurrent `lsp_pool` | `src/ui/workspace.c:213-314, 2509, 4639-4782`; `src/ui/dispatch.c:1154-1788, 4180-4185`; `src/ui/panels.c:3412, 3686-3688`; `src/ide/lsp.c:61, 1916-1964` |
| `src/ide/watcher.h` | `wsap_watcher_create`, `add_root`, `remove_root`, `clear`, `poll`, `destroy` | `src/ui/workspace.c:379, 539, 4129, 4312, 4368, 4795` |
| `src/ide/git.h` | `wsap_git_stash_save`, async `wsap_git_async_*` fetch/pull/pull-rebase/push/force-push, hunk stage/unstage/discard UI, branch picker button | `src/ui/panels.c:546-550, 2659-3072`; `src/ui/dispatch.c:627-2065, 4563-4575` |
| `src/ide/search.h` | Async `wsap_search_job_start`, project Replace-in-Files, filter bar, expand/collapse grouping | `src/ui/panels.c:1740-2208` |
| `src/ide/keymap.h` | `wsap_keymap_add_binding`, `wsap_keymap_edit_binding`, `wsap_keymap_find_conflicts` (via `open_keymap_form()`) | `src/ui/modals.c:321-335, 2425-2434, 2606-2610` |
| `src/ide/dap.h` | `wsap_dap_exit_code`, editor debug hover expand/move, prompted log breakpoints | `src/ui/panels.c:4655, 4802`; `src/ui/dispatch.c:3748-3762, 3882-3915` |
| `src/ide/settings.h` | `wsap_settings_is_path_trusted`, `autosave_ms` polling, session save/restore, `show_minimap`, `show_fps_overlay` | `src/ui/workspace.c:987-1094, 4138, 4906-5504`; `src/ui/panels.c:5250-5657` |
| `src/ide/tasks.h` | `wsap_notebook_save`, persistent Python kernel (`wsap_notebook_kernel_running`/`interrupt`/`restart`) | `src/ui/viewer_widgets.c:2146, 2255-2265`; `src/ui/dispatch.c:4962, 4992` |
| `src/ide/project.h` | `wsap_project_toggle_mark`, `clear_marks`, `marked_count` | Referenced in `src/ui/` |
| `src/editor/edit.h` | `editor_bracket_match`, `editor_auto_close`, `editor_smart_indent` | `src/ui/editor_view.c:2617, 2668, 2797` |
| `src/editor/vim.h` | `wsap_vim_init`, `wsap_vim_handle_key`, `wsap_vim_set_enabled`, `wsap_vim_status_label` | `src/ui/editor_view.c:3711-3825, 5313, 6256-6276` |
| `src/ui/modals.h` | `wsap_modals_open_char_palette` (editor and terminal), `wsap_modals_open_extensions` | `src/ui/dispatch.c:3931, 5701, 6092` |
| `src/ui/editor_view.c` | Soft wrap row caching, minimap, sticky scroll, local document highlights, code-action lightbulb, drag-select auto-scroll, interactive completion/code-action popup | `src/ui/editor_view.c:302-1194, 2970, 3324-3628, 4065, 4126, 4421, 5182, 5524, 6107` |
| `src/ui/workspace.c` | Inline buffer Find & Replace bar, dirty-close/quit confirmation, Format on Save, multi-file `WorkspaceEdit`, dev FPS and inspector overlays | `src/ui/workspace.c:987-1094, 2630-2663, 3006-3018, 6729-7128, 7553`; `src/ui/dispatch.c:1778-1788` |
| `src/ui/terminal_view.c` | Scrollback search, drag-select auto-scroll, vi motions (`h/j/k/l/w/e/b/0/$/gg/G/v/V/Ctrl-d/Ctrl-u/n/N`), double-fork `open_url_safe()`, dock terminal splits | `src/ui/terminal_view.c:131-194, 277-340, 784-816, 1152-1636` |

## Remaining Unwired Backend APIs

Counting symbol references across `src/ui/*.c` (excluding declarations in headers and definitions in `.c` files) identifies exported backend APIs that remain unused by the UI layer.

| Header | Remaining Unwired in `src/ui/` | Notable Symbols and Status |
|---|---:|---|
| `src/ide/lsp.h` | 6 | `wsap_lsp_workspace_symbol` (line 445; project symbols modal uses `symbol_index.h`), `wsap_lsp_poll_fd` (line 328; timer-polled), `wsap_lsp_start`, `wsap_lsp_start_spec`, `wsap_lsp_start_lang`, `wsap_python_venv_is_valid` |
| `src/ide/git.h` | 6 | `wsap_git_apply_hunk` (line 183) plus synchronous `fetch`/`pull`/`pull_rebase`/`push`/`force_push` (superseded by async `wsap_git_async_*`) |
| `src/ide/settings.h` | 5 | `wsap_settings_add_trusted_path` (line 116; no UI prompt writes `trusted_paths`), `wsap_settings_toggle_mode`, `wsap_settings_cycle_profile`, `wsap_settings_load_file`, `wsap_settings_save_file` |
| `src/ide/project.h` | 2 | `wsap_project_can_undo` (line 130), `wsap_project_can_redo` (line 133) |
| `src/ide/search.h` | 2 | `wsap_search_job_cancel` (line 148), `wsap_search_job_generation` (line 155) |
| `src/ide/tasks.h` | 2 | `wsap_toolchains_find` (line 127), `wsap_notebook_set_cell_source` (line 164) |
| `src/ide/dap.h` | 1 | `wsap_dap_poll_fd` (line 117; timer-polled) |
| `src/ide/watcher.h` | 1 | `wsap_watcher_fd` (line 32; timer-polled) |
| `src/ide/icon_pack.h` | 2 | `wsap_icon_packs_dir` (line 26), `wsap_icon_pack_remove` (line 92) |
| `src/ide/keymap.h` | 9 | Low-level parser/introspection helpers (`wsap_keystroke_parse`, `wsap_context_expr_*`, parse-error accessors) |
| `src/editor/undo.h` | 16 (UI layer) | Branching undo tree (`editor_undo_node_count`, `editor_undo_current_node`, `editor_undo_get_node`, `editor_undo_jump_to`) is implemented and wrapped linearly by `src/editor/document.c`, with no undo-history tree UI |
| `src/editor/journal.h`, `file.h`, `largefile.h` | 23 (UI layer) | Crash-recovery journal, atomic file state hashing, and large-file reader exist in `src/editor/` without direct `src/ui/` wiring |
| `src/editor/vim.h`, `src/ide/symbol_index.h` | 0 | All exported symbols are referenced in `src/ui/` |

In addition, `src/ide/lsp.h:352` carries a stale contract comment stating that `wsap_lsp_did_change()` sends full-document updates only, whereas `src/ide/lsp.c:61, 1916-1964` computes and sends incremental UTF-16 ranges when the server advertises `text_sync_kind == 2`. `src/ide/lsp.h` also contains no `textDocument/documentHighlight` request (local identifier highlighting in `editor_view.c:3380` covers single-file matching without semantic LSP scoping).

## Remaining Gaps and Next-Wave Plan

All baseline P0 blockers and core P1 IDE features have landed. The remaining items are focused P1/P2 polish and power-user extensions.

| # | Priority | Gap | Evidence | Disjoint Owner |
|---:|---|---|---|---|
| R-1 | P1 | Worktree trust prompt UI (`wsap_settings_add_trusted_path()` unwired) | `src/ide/settings.h:116`; `src/ui/workspace.c:4138` | `workspace.*`, `modals.c` |
| R-2 | P1 | Unopened-file / background-tab formatting in `workspace::SaveAll` and untitled-tab prompt handling | `src/ui/workspace.c:2664-2690` | `workspace.*` |
| R-3 | P1 | Semantic LSP `textDocument/documentHighlight` and `workspace/symbol` fallback in project symbols modal | `src/ide/lsp.h:445`; `src/ui/editor_view.c:3380` | `ide/lsp.*`, `modals.c`, `editor_view.*` |
| R-4 | P1 | Remove stale `full-document` comment on `wsap_lsp_did_change()` and remove unused `wsap_git_*` sync duplicates or wire `wsap_search_job_cancel()` button | `src/ide/lsp.h:352`; `src/ide/search.h:148`; `src/ide/git.h:333-356` | `ide/lsp.h`, `ide/git.h`, `panels.c` |
| R-5 | P2 | Undo history tree picker exposing `editor_undo_node_count()` and `editor_undo_jump_to()` | `src/editor/undo.h:74-88`; `src/editor/document.c:319-351` | `editor/document.*`, `panels.c` |
| R-6 | P2 | Live multibuffer and inline diff-hunk expansion (`ExpandAllDiffHunks`, `OpenSelectionsInMultibuffer`, `*Excerpts*`) | `src/ui/dispatch.c:3796, 4013-4025` | `editor_view.*`, `dispatch.c` |
| R-7 | P2 | Wire `ide->lsp_args_focused`, collapsible outline/git/settings tree state, and icon-pack removal (`wsap_icon_pack_remove()`) | `src/ui/dispatch.c:4334, 4634-4635, 5015-5016, 5482-5483`; `src/ide/icon_pack.h:92` | `panels.c`, `modals.c`, `dispatch.c` |
| R-8 | P2 | Crash-recovery journal replay and large-file viewport mode (`journal.h`, `largefile.h`) | `src/editor/journal.h`, `src/editor/largefile.h` | `editor/document.*`, `workspace.*` |
| R-9 | P2 | In-tree `panels.c` cleanup: switch `add_settings_toggle()` back to `wui_tk_checkbox_on_toggle()` now that `wui_tk/src/ui/widgets/toggle.c:592-598` accepts `WUI_TK_TOGGLE_SWITCH` | `src/ui/panels.c` (`settings_toggle_action_cb`); board `#144`/`#145` | `panels.c` |
| R-10 | P2 | Verification follow-ups from `#146`: live `gdb`/DAP paused hover evaluation, `workspace::NewWindow` spawn smoke, and `Soft Wrap` switch screenshot check | Board `#139`, `#146` | `@verifier` |

## Verification Note

No source files were edited during this audit refresh. All counts and line citations reflect the working tree on top of commit `8ee3ac3` as of 2026-12-28. Build and test verification for Waves 1–4 is recorded on the swarm board (`#139`, `#146`).
