# Language servers

Code navigation and hover depend on the active language server. `wsap_editor` starts up to two installed language servers for each open document language. For Python, `wsap_editor` prefers `ty server`, then `ruff server`, then `pyright-langserver`.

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
