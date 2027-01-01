"""Build, optionally test, and package wsap_editor.app for the processor of this Mac."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from configparser import ConfigParser
from hashlib import sha256
import json
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys
import tarfile
import urllib.request

ROOT = Path(__file__).resolve().parents[2]
MINIMUM = "14.0"
GITHUB = "https://github.com/"

# Homebrew builds its libraries for the macOS version of the build machine, so
# build them here: name -> (URL, SHA-256, CMake options). HarfBuzz uses Meson.
SOURCES = {
    "harfbuzz": (
        GITHUB + "harfbuzz/harfbuzz/releases/download/15.2.0/harfbuzz-15.2.0.tar.xz",
        "e2ec49090744383cdbe7df808c1cedaafba06a97be8dc4211fe546ba585f12cb", None),
    "yyjson": (
        GITHUB + "ibireme/yyjson/archive/refs/tags/0.13.0.tar.gz",
        "34e0f62a2bc11ab20d601e8ca1cc2b2079503aa45119a19133d89d19b94a0fae", ""),
    "pcre2": (
        GITHUB + "PCRE2Project/pcre2/releases/download/pcre2-10.50/pcre2-10.50.tar.bz2",
        "7fab184d17d8f24f52deb4eb3782af7484541913cbc75295c5d292b1cf9e1a1d",
        "PCRE2_SUPPORT_JIT=ON PCRE2_BUILD_TESTS=OFF PCRE2_BUILD_PCRE2GREP=OFF"),
    "libarchive": (
        "https://www.libarchive.org/downloads/libarchive-3.8.12.tar.xz",
        "eee4c0cd98fd69ca77fa1d8aaca8fc5ecbb93551f3f577ab4fa81cee86faa950",
        "ENABLE_TEST=OFF ENABLE_TAR=OFF ENABLE_CPIO=OFF ENABLE_CAT=OFF ENABLE_UNZIP=OFF "
        "ENABLE_OPENSSL=OFF ENABLE_LIBB2=OFF ENABLE_LZ4=OFF ENABLE_LZMA=OFF ENABLE_ZSTD=OFF "
        "ENABLE_BZip2=OFF ENABLE_LIBXML2=OFF ENABLE_EXPAT=OFF ENABLE_ICONV=OFF"),
    # The editor runs git for network access, so libgit2 needs no HTTPS or SSH.
    # Its own copy of PCRE2 would clash with the one above.
    "libgit2": (
        GITHUB + "libgit2/libgit2/archive/refs/tags/v1.9.8.tar.gz",
        "392a850a06ae1810364c0bbdf0c7c25c969a0b9191455a44c256b8c65d4fa4ff",
        "BUILD_TESTS=OFF BUILD_CLI=OFF USE_HTTPS=OFF USE_SSH=OFF USE_GSSAPI=OFF "
        "USE_AUTH_NTLM=OFF REGEX_BACKEND=regcomp_l"),
    "libpng": (
        "https://downloads.sourceforge.net/project/libpng/libpng16/1.6.59/libpng-1.6.59.tar.xz",
        "d80dd2a38a37f803cb9b6ac7b14bd6e74ddc3b654780a8380bdf93523fdb4389",
        "PNG_SHARED=OFF PNG_TESTS=OFF PNG_TOOLS=OFF PNG_FRAMEWORK=OFF"),
    "libjpeg-turbo": (
        GITHUB + "libjpeg-turbo/libjpeg-turbo/releases/download/3.2.2/libjpeg-turbo-3.2.2.tar.gz",
        "6d47c2b56790451c118a7a5d6a905c7a0f0ca51ba7adeaf5321f576d95ed385a",
        "ENABLE_SHARED=OFF WITH_TURBOJPEG=OFF WITH_TESTS=OFF WITH_TOOLS=OFF"),
    "libwebp": (
        "https://storage.googleapis.com/downloads.webmproject.org/releases/webp/libwebp-1.6.0.tar.gz",
        "e4ab7009bf0629fd11982d4c2aa83964cf244cffba7347ecd39019a9e38c4564",
        "WEBP_BUILD_ANIM_UTILS=OFF WEBP_BUILD_CWEBP=OFF WEBP_BUILD_DWEBP=OFF WEBP_BUILD_GIF2WEBP=OFF "
        "WEBP_BUILD_IMG2WEBP=OFF WEBP_BUILD_VWEBP=OFF WEBP_BUILD_WEBPINFO=OFF WEBP_BUILD_WEBPMUX=OFF "
        "WEBP_BUILD_EXTRAS=OFF"),
}
HARFBUZZ = ("tests", "docs", "utilities", "glib", "gobject", "cairo", "icu", "freetype",
            "graphite2", "introspection")
ZLIB_PC = "Name: zlib\nDescription: zlib of macOS\nVersion: 1.2.12\nLibs: -lz\n"

LICENSES = {
    "harfbuzz.txt": "harfbuzz/COPYING",
    "yyjson.txt": "yyjson/LICENSE",
    "pcre2.md": "pcre2/LICENCE.md",
    "sljit.txt": "pcre2/deps/sljit/LICENSE",
    "libarchive.txt": "libarchive/COPYING",
    "libgit2.txt": "libgit2/COPYING",
    "llhttp.txt": "libgit2/deps/llhttp/LICENSE-MIT",
    "libpng.txt": "libpng/LICENSE",
    "libjpeg-turbo.md": "libjpeg-turbo/LICENSE.md",
    "README.ijg": "libjpeg-turbo/README.ijg",
    "libwebp.txt": "libwebp/COPYING",
}
PROJECT_LICENSES = {
    "wsap_editor.txt": "LICENSE",
    "md4c.md": "subprojects/md4c/LICENSE.md",
    "wsap_vtcore.txt": "subprojects/wsap_vtcore/subprojects/term/LICENSE",
    "wui_tk.txt": "subprojects/wui_tk/LICENSE",
    "yasl.txt": "subprojects/wui_tk/subprojects/yasl/LICENSE",
    "icons/LICENSE": "assets/icons/LICENSE",
    "icons/NOTICE.md": "assets/icons/NOTICE.md",
}


def _run(log, *cmd, **kwargs):
    """Runs a command, and shows its output only if it fails."""
    with log.open("ab") as f:
        code = subprocess.run([str(c) for c in cmd], stdout=f, stderr=subprocess.STDOUT, **kwargs).returncode
    if code:
        sys.exit(f"{cmd[0]} failed. End of {log}:\n" + "\n".join(log.read_text(errors="replace").splitlines()[-30:]))


def _library(work, name, jobs):
    url, checksum, options = SOURCES[name]
    prefix, source, build = work / "deps", work / "inputs" / name, work / "build" / name
    archive = work / "inputs" / url.rsplit("/", 1)[1]
    # A build made with another version or other options does not count.
    done, state = work / "build" / (name + ".done"), repr((MINIMUM, SOURCES[name], HARFBUZZ))
    if done.exists() and done.read_text() == state:
        return
    if not archive.exists() or sha256(archive.read_bytes()).hexdigest() != checksum:
        with urllib.request.urlopen(url, timeout=60) as response:
            data = response.read()
        if sha256(data).hexdigest() != checksum:
            sys.exit(f"{url} does not match its SHA-256 checksum")
        archive.write_bytes(data)
    for path in (source, build):
        shutil.rmtree(path, ignore_errors=True)
    with tarfile.open(archive) as tar:
        top = tar.getnames()[0].split("/")[0]
        tar.extractall(work / "inputs", filter="data")
    (work / "inputs" / top).rename(source)

    log = work / "build" / (name + ".log")
    log.unlink(missing_ok=True)
    if options is None:
        _run(log, "meson", "setup", build, source, f"--prefix={prefix}", "--libdir=lib",
             "--buildtype=release", "-Ddefault_library=static", "-Dcoretext=enabled",
             *(f"-D{option}=disabled" for option in HARFBUZZ))
    else:
        _run(log, "cmake", "-S", source, "-B", build, "-G", "Ninja",
             *("-D" + option for option in [
                 "CMAKE_BUILD_TYPE=Release", f"CMAKE_INSTALL_PREFIX={prefix}", "CMAKE_INSTALL_LIBDIR=lib",
                 "BUILD_SHARED_LIBS=OFF", "BUILD_TESTING=OFF", "CMAKE_FIND_FRAMEWORK=NEVER",
                 "CMAKE_IGNORE_PREFIX_PATH=/opt/homebrew;/usr/local", *options.split()]))
    _run(log, "ninja", "-C", build, "-j", jobs, "install")
    done.write_text(state)


def _libraries(work, jobs):
    for folder in ("inputs", "build", "deps/lib/pkgconfig"):
        (work / folder).mkdir(parents=True, exist_ok=True)
    (work / "deps/lib/pkgconfig/zlib.pc").write_text(ZLIB_PC)
    parallel = min(4, jobs)
    with ThreadPoolExecutor(parallel) as pool:
        list(pool.map(lambda name: _library(work, name, max(1, jobs // parallel)), SOURCES))


def _editor(work, tests, jobs):
    build = work / ("test" if tests else "release")
    cmd = ["meson", "setup", build, ROOT, "--prefix=/usr/local", "--buildtype=release",
           "-Ddev_paths=false", "-Dprefer_static=true", "-Denabled_renderers=metal,cpu",
           "-Dgit=enabled", "-Dpcre2=enabled", "-Dtree_sitter=disabled", "-Drsvg=disabled",
           f"-Dcmake_prefix_path={work / 'deps'}", "-Dtests=" + str(tests).lower()]
    if (build / "build.ninja").exists():
        cmd.append("--reconfigure")
    subprocess.run(cmd, check=True)
    found = json.loads((build / "meson-info/intro-dependencies.json").read_text())
    missing = {"libarchive", "libjpeg", "libwebp", "libpng"}.difference(d["name"] for d in found)
    if missing:
        sys.exit("Missing dependencies: " + ", ".join(sorted(missing)))
    subprocess.run(["ninja", "-C", build, "-j", str(jobs)], check=True)
    return build


def _check(binary):
    """Stops if the program needs a library or a macOS version that another Mac can lack."""
    libraries = re.findall(r"^\t(\S+)", subprocess.check_output(["otool", "-L", binary], text=True), re.M)
    foreign = [p for p in libraries if not p.startswith(("/usr/lib/", "/System/"))]
    if foreign:
        sys.exit("The program needs libraries outside macOS: " + ", ".join(foreign))
    minimum = re.search(r"minos (\S+)", subprocess.check_output(["otool", "-l", binary], text=True))
    if not minimum or minimum[1] != MINIMUM:
        sys.exit(f"The program does not target macOS {MINIMUM}")


def _sources():
    revision = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip()
    yield f"wsap_editor {GITHUB}wenekar/wsap_editor/tree/{revision}"
    for name in ("md4c", "wui_tk", "wsap_vtcore"):
        wrap = ConfigParser()
        wrap.read(ROOT / "subprojects" / (name + ".wrap"))
        yield f'{name} {wrap["wrap-git"]["url"].removesuffix(".git")}/tree/{wrap["wrap-git"]["revision"]}'
    for name, (url, *_) in SOURCES.items():
        yield f"{name} {url}"


def _package(work, build):
    version = json.loads((build / "meson-info/intro-projectinfo.json").read_text())["version"]
    output = work / "out"
    folder = output / f"wsap_editor-{version}"
    contents = folder / "wsap_editor.app/Contents"
    shutil.rmtree(folder, ignore_errors=True)
    for name in ("MacOS", "Resources/licenses/icons", "Resources/licenses/wui_tk"):
        (contents / name).mkdir(parents=True)

    binary = contents / "MacOS/wsap_editor"
    shutil.copy(build / "src/app/wsap_editor", binary)
    subprocess.run(["strip", "-S", "-x", binary], check=True)
    _check(binary)
    plist = (ROOT / "assets/macos/Info.plist.in").read_text()
    (contents / "Info.plist").write_text(plist.replace("@VERSION@", version).replace("@MINIMUM@", MINIMUM))
    resources = contents / "Resources"
    shutil.copy(ROOT / "assets/macos/wsap_editor.icns", resources / "AppIcon.icns")
    (resources / "SOURCES.txt").write_text("\n".join(_sources()) + "\n")
    for name, path in LICENSES.items():
        shutil.copy(work / "inputs" / path, resources / "licenses" / name)
    for name, path in PROJECT_LICENSES.items():
        shutil.copy(ROOT / path, resources / "licenses" / name)
    for notice in (ROOT / "subprojects/wui_tk/LICENSES").iterdir():
        shutil.copy(notice, resources / "licenses/wui_tk" / notice.name)
    shutil.copy(ROOT / "tools/macos/README.txt", folder)
    shutil.copy(ROOT / "subprojects/wui_tk/tools/session/viewer.html", folder)

    # "-" is an ad-hoc signature, which needs no certificate.
    identity = os.environ.get("MACOS_SIGN_IDENTITY", "-")
    app = contents.parent
    subprocess.run(["codesign", "--force", "--sign", identity, app], check=True)
    subprocess.run(["codesign", "--verify", "--deep", "--strict", app], check=True)

    archive = output / f"{folder.name}-macos-{platform.machine()}.zip"
    archive.unlink(missing_ok=True)
    subprocess.run(["ditto", "-c", "-k", "--norsrc", "--noextattr", "--keepParent", folder, archive], check=True)
    checksum = sha256(archive.read_bytes()).hexdigest()
    (output / "SHA256SUMS-macos").write_text(f"{checksum}  {archive.name}\n")
    print(archive, checksum)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("work", type=Path, help="Directory for sources, builds, and the ZIP")
    parser.add_argument("--test", action="store_true", help="Build and run all tests without packaging")
    parser.add_argument("-j", type=int, default=os.cpu_count())
    args = parser.parse_args()
    work = args.work.resolve()
    if not args.test and subprocess.check_output(
            ["git", "status", "--porcelain", "--untracked-files=normal"], cwd=ROOT):
        sys.exit("Commit local changes before packaging a source revision.")
    # Use only the libraries built here. Without this, Homebrew libraries win. The
    # prefix maps keep the folders of this computer out of the program.
    maps = f"-ffile-prefix-map={ROOT}/= -ffile-prefix-map={work}/="
    os.environ.update(MACOSX_DEPLOYMENT_TARGET=MINIMUM, PKG_CONFIG_PATH="",
                      PKG_CONFIG_LIBDIR=str(work / "deps/lib/pkgconfig"),
                      CFLAGS=maps, CXXFLAGS=maps, OBJCFLAGS=maps)
    _libraries(work, args.j)
    build = _editor(work, args.test, args.j)
    if args.test:
        subprocess.run(["meson", "test", "-C", build, "--no-rebuild", "--print-errorlogs"], check=True)
    else:
        _package(work, build)


if __name__ == "__main__":
    main()
