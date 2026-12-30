# Find All References

The Find All References action (`WSAP_ACT_EDITOR_FIND_ALL_REFERENCES`, `editor::FindAllReferences`) queries the active language server for symbol references and opens the references picker (`WSAP_MODAL_REFERENCES`) without moving the originating caret until confirmation. Preserving the invocation position on empty, single-match, and multi-match responses matches the default non-jumping behavior of Visual Studio Code Find All References (`references-view.findReferences`) and Zed `editor::FindAllReferences`.

## Response behavior

| Response | Behavior | Caret movement on invocation |
|---|---|---|
| LSP error | Displays toast `"LSP references request failed"` | None |
| 0 references or no convertible file paths | Displays toast `"No references found"` | None |
| 1 reference | Opens `WSAP_MODAL_REFERENCES` with the entry (`rel_path:line:col` and trimmed source-line snippet) | None until confirmed |
| Multiple references | Opens `WSAP_MODAL_REFERENCES` sorted by file path, line, and column, listing `rel_path:line:col` and trimmed source-line snippet | None until confirmed |

## Picker controls

`WSAP_MODAL_REFERENCES` uses the shared modal picker controls in `src/ui/modals.c`:

| Input | Action |
|---|---|
| Typing | Fuzzy-filters references by relative `path:line:col` or source-line snippet |
| `Up` / `Down` / `Ctrl+P` / `Ctrl+N` | Moves selection one row |
| `PageUp` / `PageDown` | Moves selection ten rows |
| `Ctrl+Home` / `Ctrl+End` | Jumps to the first or last visible row |
| `Enter` or clicking a row | Closes the modal and opens the selected reference at its 1-based line and column |
| `Escape` | Closes the modal and restores focus to the active editor without moving the caret |

Snippet previews read from open documents (including unsaved edits) before falling back to files on disk, preserving line-number alignment with active LSP documents. Opening `WSAP_MODAL_REFERENCES` does not overwrite `ide->last_picker_kind`, so reopening the last picker continues to target user-invoked fuzzy pickers such as Command Palette or File Finder.
