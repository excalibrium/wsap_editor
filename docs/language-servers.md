# Language servers

Code navigation and hover depend on the active language server. `wsap_editor` starts up to two installed servers for the language of an open file. For Python, `wsap_editor` prefers `ty server`, then `ruff server`, then `pyright-langserver`.

## Configuration

"Settings → Language & Tools → Language Servers" lists every recognized language server with its version and workspace folders, or the reason it is not running. Clicking "Configure" opens fields for the server executable path, arguments, and environment variables. Quotes and backslashes parse as in a shell without variable or glob expansion. "Save and Restart" writes `settings.json` and restarts the server.

You can also edit `settings.json` directly using the same `lsp` structure as Zed:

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

The status bar displays the language servers for the active file and marks any server that failed. In the command palette, "Editor: Restart Language Server" restarts every server attached to the active file, "Restart Language Server: ty" restarts a single server, and "Language Servers: Configure" opens the server configuration view.

When Meson detects `ty` during setup, `meson test -C build ui_ty_navigation_test` verifies references, definition jumps, and returns across Python classes and methods.
