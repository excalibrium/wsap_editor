"""Build, optionally test, and package a native x64 Windows editor."""

import argparse
from configparser import ConfigParser
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import zipfile

# The Windows embeddable Python distribution omits the script directory.
sys.path.insert(0, str(Path(__file__).resolve().parent))
from deps import SOURCES

ROOT = Path(__file__).resolve().parents[2]
CRT = ("msvcp140.dll", "vcruntime140.dll", "vcruntime140_1.dll")


def _revision(archive_revision):
    if (ROOT / ".git").exists():
        if subprocess.check_output(["git", "status", "--porcelain", "--untracked-files=normal"], cwd=ROOT):
            sys.exit("Commit local changes before packaging a source revision.")
        return subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip()
    if not re.fullmatch("[0-9a-f]{40}", archive_revision or ""):
        sys.exit("Pass --archive-revision with the full SHA of the exported source tree.")
    return archive_revision


def _executable(name):
    exe = shutil.which(name)
    if not exe:
        sys.exit(f"Missing {name} on PATH")
    return Path(exe).as_posix()


def _configure(work, prefix, meson, tests, offline):
    pkgs = [work / "deps/lib/pkgconfig", prefix / "lib/pkgconfig", prefix / "share/pkgconfig"]
    os.environ.update(PKG_CONFIG_PATH=os.pathsep.join(map(str, pkgs)),
                      CMAKE_PREFIX_PATH=str(prefix))
    config = work / "native.ini"
    binary = {
        "python3": Path(sys.executable).as_posix(),
        "glslc": _executable("glslc"),
        "pkg-config": _executable("pkgconf"),
    }
    settings = {
        "cmake_prefix_path": [prefix.as_posix()],
        "pkg_config_path": [p.as_posix() for p in pkgs],
        "b_vscrt": "md",
        "c_args": ["/Gy", "/Gw"],
        "cpp_args": ["/Gy", "/Gw", "/Zc:inline"],
        "c_link_args": ["/LTCG", "/OPT:REF", "/OPT:ICF"],
        "cpp_link_args": ["/LTCG", "/OPT:REF", "/OPT:ICF"],
    }
    with config.open("w", encoding="utf-8") as f:
        for section, values in (("binaries", binary), ("built-in options", settings)):
            print(f"[{section}]", file=f)
            for name, val in values.items():
                print(f"{name} = {val!r}", file=f)
    build = work / ("test" if tests else "release")
    cmd = [*meson, "setup", build, ROOT, "--native-file", config,
           "--buildtype=release", "-Ddev_paths=false", "-Denabled_renderers=vulkan,cpu",
           "-Dgit=enabled", "-Dpcre2=enabled", "-Dtree_sitter=enabled", "-Drsvg=disabled",
           "-Dprefer_static=false", "-Dtests=" + str(tests).lower(),
           "-Db_lto=" + str(not tests).lower()]
    if offline:
        cmd.append("--wrap-mode=nodownload")
    if (build / "build.ninja").exists():
        cmd.append("--reconfigure")
    subprocess.run(cmd, check=True)
    metadata = build / "meson-info"
    dependencies = json.loads((metadata / "intro-dependencies.json").read_text(encoding="utf-8"))
    required = {"libarchive", "libjpeg", "libwebp", "libpng", "lunasvg", "plutovg",
                *(n for n in SOURCES if n.startswith("tree-sitter-"))}
    missing = required.difference(d["name"] for d in dependencies)
    if missing:
        sys.exit("Missing Windows dependencies: " + ", ".join(sorted(missing)))
    return build


def _notices(work, prefix):
    for name in ("brotli", "bzip2", "freetype", "harfbuzz", "libarchive", "libpng",
                 "libwebp", "utf8proc", "vulkan-headers", "zlib"):
        yield f"{name}.txt", prefix / "share" / name / "copyright"
    for name in SOURCES:
        if name.startswith("tree-sitter") or name in ("yyjson", "lunasvg"):
            yield f"{name}.txt", next((work / "inputs" / name).glob("LICENSE*"))
    other = {
        "libgit2.txt": "libgit2/COPYING",
        "libgit2-pcre2.md": "libgit2/deps/pcre2/LICENCE.md",
        "libgit2-zlib.txt": "libgit2/deps/zlib/LICENSE",
        "llhttp.txt": "libgit2/deps/llhttp/LICENSE-MIT",
        "pcre2.md": "pcre2/LICENCE.md",
        "sljit.txt": "pcre2/deps/sljit/LICENSE",
        "libjpeg-turbo.md": "jpeg/LICENSE.md",
        "README.ijg": "jpeg/README.ijg",
        "plutovg.txt": "lunasvg/plutovg/LICENSE",
    }
    for name, path in other.items():
        yield name, work / "inputs" / path
    for name, path in {
        "wsap_editor.txt": "LICENSE",
        "md4c.md": "subprojects/md4c/LICENSE.md",
        "wsap_vtcore.txt": "subprojects/wsap_vtcore/subprojects/term/LICENSE",
        "wui_tk.txt": "subprojects/wui_tk/LICENSE",
        "yasl.txt": "subprojects/wui_tk/subprojects/yasl/LICENSE",
        "icons/LICENSE": "assets/icons/LICENSE",
        "icons/NOTICE.md": "assets/icons/NOTICE.md",
    }.items():
        yield name, ROOT / path
    for notice in (ROOT / "subprojects/wui_tk/LICENSES").iterdir():
        if notice.is_file():
            yield "wui_tk/" + notice.name, notice


def _package(work, prefix, build, revision):
    project = build / "meson-info/intro-projectinfo.json"
    version = json.loads(project.read_text(encoding="utf-8"))["version"]
    exe = build / "src/app/wsap_editor.exe"
    redist = Path(os.environ["VCToolsRedistDir"]) / "x64/Microsoft.VC143.CRT"
    folder = f"wsap_editor-{version}"
    output = work / "out"
    output.mkdir(exist_ok=True)
    archive = output / f"{folder}-windows-x86_64-msvc.zip"
    sources = [f"wsap_editor https://github.com/wenekar/wsap_editor/tree/{revision}"]
    for name in ("md4c", "wui_tk", "wsap_vtcore"):
        wrap = ConfigParser()
        wrap.read(ROOT / "subprojects" / (name + ".wrap"))
        url = wrap["wrap-git"]["url"].removesuffix(".git")
        sources.append(f'{name} {url}/tree/{wrap["wrap-git"]["revision"]}')
    sources.extend(f"{name} https://github.com/{repo}/tree/{rev}" for name, (repo, rev) in SOURCES.items())
    with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        z.write(exe, f"{folder}/wsap_editor.exe")
        for dll in CRT:
            z.write(redist / dll, f"{folder}/{dll}")
        z.write(ROOT / "assets/wsap_editor.svg", f"{folder}/wsap_editor.svg")
        z.write(ROOT / "tools/windows/README.txt", f"{folder}/README.txt")
        z.write(ROOT / "subprojects/wui_tk/tools/session/viewer.html", f"{folder}/viewer.html")
        z.writestr(f"{folder}/SOURCES.txt", "\r\n".join(sources) + "\r\n")
        for name, path in _notices(work, prefix):
            z.write(path, f"{folder}/licenses/{name}")
    checksum = sha256(archive.read_bytes()).hexdigest()
    (output / "SHA256SUMS-windows").write_bytes(f"{checksum}  {archive.name}\n".encode("ascii"))
    print(archive, checksum)


def main():
    """Build the editor from a checkout or from an identified source archive."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("work", type=Path, help="Directory populated by deps.py")
    parser.add_argument("--prefix", type=Path, required=True, help="Static vcpkg target prefix with /MD CRT")
    parser.add_argument("--meson", help="Path to meson.py, if Meson is absent from PATH")
    parser.add_argument("--offline", action="store_true", help="Disable Meson wrap downloads")
    parser.add_argument("--test", action="store_true", help="Build and run all tests without packaging")
    parser.add_argument("--archive-revision", help="Full source SHA for archives without Git metadata")
    parser.add_argument("-j", type=int, default=8)
    args = parser.parse_args()
    work, prefix = args.work.resolve(), args.prefix.resolve()
    if not args.test:
        revision = _revision(args.archive_revision)
    meson = [sys.executable, args.meson] if args.meson else ["meson"]
    build = _configure(work, prefix, meson, args.test, args.offline)
    subprocess.run(["ninja", "-C", build, "-j", str(args.j)], check=True)
    if args.test:
        subprocess.run([*meson, "test", "-C", build, "--no-rebuild", "--print-errorlogs",
                        "--timeout-multiplier", "2", "-j", str(min(4, args.j))], check=True)
    else:
        _package(work, prefix, build, revision)


if __name__ == "__main__":
    main()
