# Language servers

Code navigation and hover depend on the active language server. `wsap_editor` starts up to two installed language servers for each open document language. For Python, `wsap_editor` prefers `ty server`, then `ruff server`, then `pyright-langserver`.

## Check a workspace

Open the command palette and run **Diagnostics: Check Workspace**, or click the refresh button in Problems or Project Diagnostics. A report can include files that have never been open. Choose a problem to open its source at the reported line and column. The editor converts UTF-16 columns to byte offsets when it opens the file.

| Action | Effect |
|---|---|
| Check Workspace | Ask active servers that offer [workspace diagnostics](https://microsoft.github.io/language-server-protocol/specifications/lsp/3.17/specification/#workspace_diagnostic) for a fresh report. If the Files tree contains a Python file, `pyproject.toml`, or `ty.toml`, the editor can also start the Python servers. |
| Change files | Group notifications from the file watcher for 350 ms before requesting an updated report from a subscribed server. |
| Pause refresh | Keep the displayed problems while newer reports arrive. Resume applies reports that still match the file. |
| Stop Workspace Checks | Cancel pending checks and remove their results. Servers can still publish individual file reports. |

[ty](https://docs.astral.sh/ty/reference/editor-settings/#diagnosticmode) provides project reports and publishes updates for open Python files. Other servers determine their own coverage. The editor keeps each server's results separate and discards closed-file reports outside the project.

### Run a type checker as a task

Use **Task: Spawn** to select a configured checker. **Task: Rerun** repeats the last task. The editor launches the executable directly with its arguments, environment overrides and working directory. Only an explicit task invocation runs this command. Workspace refreshes and file changes do not run project tasks.

This entry in a trusted folder's `.zed/tasks.json` runs `ty` even when language servers are off.

```json
[
  {
    "label": "Check Python types",
    "command": "ty",
    "args": ["check", "--output-format", "concise"],
    "problem_matcher": "file:line"
  }
]
```

| Setting | Behavior |
|---|---|
| `problem_matcher` | `file:line` reads lines such as `src/main.py:4:9: error: invalid assignment`. The column is optional. Coordinates start at 1. The parser also accepts `error[code] message`. |
| `cwd` | Relative directories resolve against the task's project folder. User tasks default to the active file's project or the first open folder. |
| Output | The checker can write to stdout or stderr. The editor rejects output at 8 MiB or above and reports with more than 65,536 findings. |
| Results | The newest successful checker replaces the previous task's reports and leaves language server results intact. A failed run without diagnostics retains the last report. Stop Workspace Checks cancels the checker and clears its results. |

## Completion and imports

Press `Ctrl+Space` to request completions. When a server such as `ty` suggests a name from another module, the popup includes the module when the server supplies it. Select the suggestion and press `Enter` or `Tab`. Use `Shift+Enter` to replace the rest of the word when the server offers separate insert and replace ranges.

The editor applies the completion and its [additional text edits](https://microsoft.github.io/language-server-protocol/specifications/lsp/3.17/specification/#completionItem) in a single undo step. For example, selecting `Path` from `pathlib` can add `from pathlib import Path` at the top of the file. If the edits overlap or the source has changed outside the typed prefix, request completions again.

## Configuration

"Settings → Language & Tools → Language Servers" lists every recognized language server with its version, workspace directories, or the reason the server is not running. Clicking "Configure" opens fields for the server executable path, arguments, and environment variables. `wsap_editor` parses quotes and backslashes with shell-like escaping without variable or glob expansion. "Save and Restart" writes `settings.json` and restarts the server.

`settings.json` accepts the same `lsp` object schema as Zed:

```json
{
  "lsp": {
    "ty": {
      "binary": {
        "path": "~/.local/bin/ty",
        "arguments": ["server"],
        "env": { "TY_LOG": "debug" }
      }
    }
  }
}
```

| Key | Behavior |
|---|---|
| `path` | Optional path starting with `/` or `~/`, or a command name resolved through `PATH` |
| `arguments` | Optional array replacing the default server arguments |
| `env` | Optional environment map taking precedence over editor and Python environment variables |

`wsap_editor` ignores unrecognized keys under `lsp` and omits those keys when saving `settings.json`.

## Status, restarts, and verification

The status bar displays the language servers attached to the active document and marks any server that failed. In the command palette, "Editor: Restart Language Server" restarts every server attached to the active document, "Restart Language Server: ty" restarts a single server, and "Language Servers: Configure" opens the server configuration view.

When Meson detects `ty` during setup, `meson test -C build ui_ty_navigation_test` verifies reference search, definition jumps, and jump-back navigation across Python classes and methods.
