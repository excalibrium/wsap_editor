wsap_editor for Windows x64

Extract the entire ZIP into one folder and run wsap_editor.exe. Keep the three
Visual C++ runtime DLLs beside the executable. No installer is required.

The editor prefers Vulkan on compatible hardware and automatically falls back
to CPU rendering. Set WSAP_RENDERER=cpu to force the CPU renderer.

By default, settings and keymap overrides go in %APPDATA%\wsap_editor.
Themes, snippets, and icon packs use %LOCALAPPDATA%\wsap_editor. Existing
XDG_CONFIG_HOME and XDG_DATA_HOME overrides take precedence.

The integrated terminal uses Windows pseudoconsoles. Install Python or language
servers separately when you need them. Add the programs to PATH or select their
locations in the editor.

SOURCES.txt identifies the source revision. The licenses folder contains the
editor license and third-party notices.

Choose Help > Start Performance Recording and click REC to save a timing trace.
Open viewer.html in a browser and drop the .wui.json file onto the page.
Playback works offline.

https://github.com/wenekar/wsap_editor
