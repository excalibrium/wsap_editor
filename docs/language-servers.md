# Language servers

Code navigation and hover depend on the active language server. `wsap_editor` starts up to two installed language servers for each open document language. For Python, `wsap_editor` prefers `ty server`, then `ruff server`, then `pyright-langserver`.

## Check a workspace

Open the command palette and run "Diagnostics: Check Workspace", or click the refresh button in Problems or Project Diagnostics, to scan the project—including unopened files. Select any problem to open its file at the reported line and column.

Workspace checks query active servers that support [workspace diagnostics](https://microsoft.github.io/language-server-protocol/specifications/lsp/3.17/specification/#workspace_diagnostic) and automatically start Python servers when the workspace contains a Python file, `pyproject.toml`, or `ty.toml`. After you edit a file, `wsap_editor` waits 350 ms before requesting an updated report from active servers. Pause refresh to keep the current list steady while newer reports arrive; resuming applies updates that still match the current files. Run "Diagnostics: Stop Workspace Checks" to cancel pending checks and clear workspace results while keeping diagnostics published for open files.

[ty](https://docs.astral.sh/ty/reference/editor-settings/#diagnosticmode) reports diagnostics across the entire project and publishes live updates for open Python files, while other servers control their own workspace coverage. `wsap_editor` keeps each server's results separate and ignores closed-file reports outside the workspace.

### Run a type checker as a task

Use "Task: Spawn" to run a configured checker and "Task: Rerun" to repeat the last task. `wsap_editor` launches the executable directly with its configured arguments, environment overrides, and working directory. Tasks run only when invoked explicitly; workspace refreshes and file edits never launch them automatically.

This entry in a trusted folder's `.zed/tasks.json` runs `ty` even when language servers are disabled:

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

| Key | Behavior |
|---|---|
| `problem_matcher` | `"file:line"` parses 1-based `path:line[:col]: severity: message` and `error[code] message` lines |
| `cwd` | Working directory; relative paths resolve against the task's project folder (user tasks default to the active file's project or the first open folder) |

Checkers can write diagnostics to stdout or stderr; output at or above 8 MiB or exceeding 65,536 findings is rejected. Each successful run replaces previous task diagnostics without clearing language server results, while a failed run with no parsed diagnostics preserves the previous report. "Diagnostics: Stop Workspace Checks" cancels a running checker and clears its results.

## Completion and imports

Press `Ctrl+Space` to request completions. When a server such as `ty` suggests a symbol from another module, the popup shows the source module alongside the item. Press `Enter` or `Tab` to accept the completion, or `Shift+Enter` to replace the rest of the current word when the server provides a replace range.

Accepting a completion applies both the text and any [additional text edits](https://microsoft.github.io/language-server-protocol/specifications/lsp/3.17/specification/#completionItem)—such as adding `from pathlib import Path` when completing `Path`—in a single undo step. If the file changed while the menu was open or the server returns overlapping edits, request completions again.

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
| `path` | Optional command name resolved through `PATH` or an absolute path such as `C:/Tools/ty.exe` or `/usr/bin/ty`. The editor expands `~/` when `HOME` is set. |
| `arguments` | Optional array replacing the default server arguments |
| `env` | Optional environment map taking precedence over editor and Python environment variables |

On Windows, enter a server name such as `pyright-langserver` or `typescript-language-server` even if npm installed a `.cmd` file. The editor uses `PATH` and `PATHEXT` to find the server. It launches `.exe` and `.com` files directly, supports App Execution Aliases, and runs `.cmd` and `.bat` files through the system `cmd.exe`. Keep server arguments in `arguments`.

Windows treats environment names as case-insensitive. If you set both `PATH` and `Path`, the last value controls both detection and startup.

`wsap_editor` ignores unrecognized keys under `lsp` and omits those keys when saving `settings.json`.

## Status and restarts

The status bar displays the language servers attached to the active document and marks any server that failed. In the command palette, "Editor: Restart Language Server" restarts every server attached to the active document, "Restart Language Server: ty" restarts a single server, and "Language Servers: Configure" opens the server configuration view.
