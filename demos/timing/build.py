"""Package the two editor recordings with the toolkit's offline viewer."""

import argparse
import gzip
from pathlib import Path
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo


def main():
    """Write a portable timing demo to a new ZIP file."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="New archive path")
    args = parser.parse_args()
    here = Path(__file__).resolve().parent
    kit = here.parents[1] / "subprojects/wui_tk"
    viewer = kit / "tools/session/viewer.html"
    if not viewer.is_file():
        parser.error("Run meson setup build in the editor checkout to fetch wui_tk.")
    try:
        files = {
            "README.md": (here / "README.md").read_bytes(),
            "LICENSE": (kit / "LICENSE").read_bytes(),
            "viewer.html": viewer.read_bytes(),
        }
        for name in ("verified-vk180.wui.json", "injected-lanes.wui.json"):
            files[name] = gzip.decompress((here / (name + ".gz")).read_bytes())
        with ZipFile(args.output, "x") as archive:
            for name, contents in files.items():
                # Fixed timestamps and permissions make repeated builds comparable.
                info = ZipInfo("wsap-timing-demo/" + name)
                info.create_system = 3
                info.external_attr = 0o100644 << 16
                archive.writestr(info, contents, compress_type=ZIP_DEFLATED, compresslevel=9)
    except (OSError, EOFError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
