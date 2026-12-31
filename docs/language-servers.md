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
