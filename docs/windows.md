# Windows x64

[![A C project in wsap_editor on Windows 11 with MSVC build output and timer measurements in the integrated terminal](screenshots/windows.png)](screenshots/windows.png)

## Run the portable build

Download the [MSVC ZIP](https://github.com/wenekar/wsap_editor/releases/download/v0.2.0/wsap_editor-0.2.0-windows-x86_64-msvc.zip) and [SHA-256 checksum](https://github.com/wenekar/wsap_editor/releases/download/v0.2.0/SHA256SUMS-windows) from the same release. Run these commands in PowerShell from the download directory.

```powershell
$zip = 'wsap_editor-0.2.0-windows-x86_64-msvc.zip'
$expected = (Get-Content .\SHA256SUMS-windows -First 1).Split(' ')[0]
if ((Get-FileHash $zip -Algorithm SHA256).Hash -ne $expected) { throw 'Checksum mismatch' }
Expand-Archive -LiteralPath $zip -DestinationPath .
.\wsap_editor-0.2.0\wsap_editor.exe
```

Keep the three Visual C++ runtime DLLs beside `wsap_editor.exe`. The ZIP includes the application, runtime libraries, icon, source references, and license notices. The executable is unsigned.

| Feature | Windows behavior |
|---|---|
| Rendering | The editor prefers compatible Vulkan hardware and falls back to CPU rendering. Set `$env:WSAP_RENDERER = 'cpu'` before launch to force the CPU renderer. The ZIP does not include a Vulkan driver. |
| Terminal | The integrated terminal uses Windows pseudoconsoles (ConPTY). |
| Settings and key bindings | `%APPDATA%\wsap_editor` by default. `XDG_CONFIG_HOME` overrides the parent folder. |
| Themes, snippets, and icons | `%LOCALAPPDATA%\wsap_editor` by default. `XDG_DATA_HOME` overrides the parent folder. |
| External tools | Install Git for remote operations and the Python interpreter, language servers, and debug adapters that your projects use. Add them to `PATH` or configure their locations in the editor. |

## Build with MSVC

The [release notes](https://github.com/wenekar/wsap_editor/releases/tag/v0.2.0) and the ZIP's `SOURCES.txt` identify the exact Windows source revision. The original 0.2.0 source archive predates the port. Start with a clean checkout of the Windows revision so Meson can download the pinned subprojects.

| Requirement | Details |
|---|---|
| Compiler | Visual Studio 2022 with the x64 C++ build tools, v143 runtime redistributables, and Windows SDK. The Windows build used MSVC 19.44. |
| Tools on `PATH` | Python 3.10 or newer, Meson 1.6 or newer, Ninja, Git, CMake, NASM, and vcpkg |
| Dependency selection | [vcpkg manifest](../tools/windows/vcpkg.json), [x64 triplet](../tools/windows/x64-windows-editor.cmake), and [pinned sources](../tools/windows/deps.py) |
| Verification | Windows 11 x64 in WinBoat, with the CPU renderer and a separate software Vulkan driver |

From the repository root in an x64 Developer PowerShell, install the static libraries and host tools. The triplet links the Visual C++ runtime dynamically (`/MD`). NASM assembles the SIMD routines in libjpeg-turbo.

```powershell
$work = Join-Path $PWD 'build-windows'
$vp = Join-Path $work 'vcpkg_installed'
$tools = Join-Path $PWD 'tools\windows'
vcpkg install --triplet=x64-windows-editor --host-triplet=x64-windows `
    "--overlay-triplets=$tools" "--x-manifest-root=$tools" "--x-install-root=$vp"
$env:PATH = "$vp\x64-windows\tools\pkgconf;$vp\x64-windows\tools\shaderc;$env:PATH"
python tools\windows\deps.py $work
```

Run the tests first. If `ty` is on `PATH` at setup time, the suite also runs [Python navigation and file-change checks](language-servers.md). The packaging command builds a separate optimized executable with link-time code generation. It records the Git revision and refuses to package a checkout with uncommitted changes.

```powershell
$prefix = Join-Path $vp 'x64-windows-editor'
python tools\windows\build.py $work --prefix $prefix --test
python tools\windows\build.py $work --prefix $prefix
Get-ChildItem "$work\out"
```

For an offline build, use `deps.py WORK --fetch-only` to populate `WORK\inputs` on a connected machine. Transfer that directory, the vcpkg installation, and a source tree with the Meson subprojects already downloaded. Pass `--offline` to both scripts. If the source export omits Git metadata, pass `--archive-revision` with the full editor commit ID to the packaging command.
