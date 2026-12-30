"""Build the extra static libraries for a native Windows editor build."""

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys

# Keep the five grammar revisions in sync with their generated C parsers.
SOURCES = {
    "yyjson": ("ibireme/yyjson", "6447536015f3d600f3d65323b10976103b337ca7"),
    "tree-sitter": ("tree-sitter/tree-sitter", "7f534862c3ec939c3a6ee147f7600ef5c1bf900f"),
    "tree-sitter-c": ("tree-sitter/tree-sitter-c", "7fa1be1b694b6e763686793d97da01f36a0e5c12"),
    "tree-sitter-lua": ("tree-sitter-grammars/tree-sitter-lua", "10fe0054734eec83049514ea2e718b2a56acd0c9"),
    "tree-sitter-markdown": ("tree-sitter-grammars/tree-sitter-markdown", "f969cd3ae3f9fbd4e43205431d0ae286014c05b5"),
    "tree-sitter-query": ("tree-sitter-grammars/tree-sitter-query", "a225e21d81201be77da58de614e2b7851735677a"),
    "tree-sitter-vimdoc": ("neovim/tree-sitter-vimdoc", "f061895a0eff1d5b90e4fb60d21d87be3267031a"),
    "jpeg": ("libjpeg-turbo/libjpeg-turbo", "af9c1c268520a29adf98cad5138dafe612b3d318"),
    "pcre2": ("PCRE2Project/pcre2", "f454e231fe5006dd7ff8f4693fd2b8eb94333429"),
    "pcre2/deps/sljit": ("zherczeg/sljit", "45f910b78c6605ebf5b53d3ec7cb00f2312fe417"),
    "libgit2": ("libgit2/libgit2", "22ebbe6b04048de51b74d4735de48503f9f3a7b6"),
    "lunasvg": ("sammycage/lunasvg", "83c58df8103dc7dca423dfd824992af94d49bed6"),
}

CMAKE_FLAGS = {
    "jpeg": ["WITH_SIMD=ON", "REQUIRE_SIMD=ON", "ENABLE_SHARED=OFF", "WITH_CRT_DLL=ON",
             "WITH_TURBOJPEG=OFF", "WITH_TOOLS=OFF", "WITH_TESTS=OFF"],
    "pcre2": ["PCRE2_BUILD_TESTS=OFF", "PCRE2_BUILD_PCRE2GREP=OFF", "PCRE2_SUPPORT_JIT=ON"],
    "libgit2": ["BUILD_CLI=OFF", "BUILD_TESTS=OFF", "USE_BUNDLED_ZLIB=ON",
                "STATIC_CRT=OFF", "USE_HTTPS=WinHTTP"],
    "lunasvg": ["LUNASVG_BUILD_EXAMPLES=OFF"],
}


def _fetch(folder, repo, revision):
    if not (folder / ".git").exists():
        folder.mkdir(parents=True, exist_ok=True)
        if any(folder.iterdir()):
            sys.exit(f"Expected an empty source directory at {folder}")
        subprocess.run(["git", "init", "-q", folder], check=True)
        subprocess.run(["git", "fetch", "--depth=1", f"https://github.com/{repo}.git", revision],
                       cwd=folder, check=True)
        subprocess.run(["git", "-c", "core.autocrlf=false", "checkout", "--detach", revision],
                       cwd=folder, check=True)
    head = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=folder, text=True).strip()
    if head != revision:
        sys.exit(f"Unexpected revision in {folder}. Expected {revision}, found {head}")


def _parser(name, src, obj, prefix):
    include = prefix / "include"
    headers = include / "tree_sitter"
    headers.mkdir(exist_ok=True, parents=True)
    if name == "yyjson":
        version = "0.13.0"
        shutil.copy2(src / "src/yyjson.h", include)
        files = [src / "src/yyjson.c"]
    elif name == "tree-sitter":
        version = "0.26.9"
        shutil.copy2(src / "lib/include/tree_sitter/api.h", headers)
        files = [src / "lib/src/lib.c"]
    else:
        version = json.loads((src / "package.json").read_text(encoding="utf-8"))["version"]
        header = next(p for p in src.rglob(name + ".h") if "bindings/c/" in p.as_posix())
        shutil.copy2(header, headers)
        parser = (src / name if name == "tree-sitter-markdown" else src) / "src"
        files = [parser / "parser.c"]
        if (parser / "scanner.c").exists():
            files.append(parser / "scanner.c")
    obj.mkdir(parents=True, exist_ok=True)
    subprocess.run(["cl", "/nologo", "/c", "/O2", "/MD", "/utf-8", "/std:c17", "/bigobj",
                    "/D_CRT_SECURE_NO_WARNINGS", f"/I{include}", f"/I{files[0].parent}", *files],
                   cwd=obj, check=True)
    lib = prefix / "lib"
    subprocess.run(["lib", "/nologo", f"/out:{lib / name}.lib", *[f.stem + ".obj" for f in files]],
                   cwd=obj, check=True)
    pc = lib / "pkgconfig" / (name + ".pc")
    pc.write_text('prefix=${pcfiledir}/../..\n'
                  f'Name: {name}\nDescription: {name}\nVersion: {version}\n'
                  'Libs: "-L${prefix}/lib" -l' + name + '\nCflags: "-I${prefix}/include"\n',
                  encoding="utf-8")


def _cmake(name, src, obj, prefix, jobs):
    flags = CMAKE_FLAGS[name]
    subprocess.run(["cmake", "-G", "Ninja", "-S", src, "-B", obj, "-DCMAKE_BUILD_TYPE=Release",
                    "-DBUILD_SHARED_LIBS=OFF", "-DCMAKE_INSTALL_LIBDIR=lib",
                    f"-DCMAKE_INSTALL_PREFIX={prefix.as_posix()}",
                    *["-D" + option for option in flags]], check=True)
    subprocess.run(["cmake", "--build", obj, "--target", "install", "-j", str(jobs)], check=True)
    # These upstream .pc files assume Unix library names or omit Win32 imports.
    fixes = {
        "jpeg": ("libjpeg", "-ljpeg", "-ljpeg-static"),
        "pcre2": ("libpcre2-8", "-lpcre2-8", "-lpcre2-8-static"),
        "libgit2": ("libgit2", "-lgit2", "-lgit2 -lwinhttp -lrpcrt4 -lcrypt32 -lole32 -lws2_32 -lsecur32"),
    }
    if name in fixes:
        package, old, new = fixes[name]
        pc = prefix / "lib/pkgconfig" / (package + ".pc")
        lines = pc.read_text(encoding="utf-8").splitlines()
        for i, line in enumerate(lines):
            if line.startswith("Libs:") and line.rstrip().endswith(old):
                lines[i] = line.rstrip().removesuffix(old) + new
        pc.write_text("\n".join(lines) + "\n", encoding="utf-8")


def main():
    """Populate a private prefix. Offline builds use pre-exported source trees."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("work", type=Path)
    parser.add_argument("--offline", action="store_true", help="Use existing trees in WORK/inputs")
    parser.add_argument("--fetch-only", action="store_true", help="Fetch sources without compiling")
    parser.add_argument("-j", type=int, default=8)
    args = parser.parse_args()
    work = args.work.resolve()
    inputs = work / "inputs"
    if not args.offline:
        for name, (repo, rev) in SOURCES.items():
            _fetch(inputs / name, repo, rev)
    if args.fetch_only:
        return
    prefix = work / "deps"
    (prefix / "lib/pkgconfig").mkdir(parents=True, exist_ok=True)
    for name in SOURCES:
        src, obj = inputs / name, work / "obj" / name
        if name in CMAKE_FLAGS:
            _cmake(name, src, obj, prefix, args.j)
        elif "/" not in name:
            _parser(name, src, obj, prefix)


if __name__ == "__main__":
    main()
