#!/usr/bin/env python3
"""Apply maintained wrap overlays and clean only configured Meson trees."""

import argparse
from pathlib import Path

from common import REPO_ROOT, run


def main() -> None:
    """Handle conditional filesystem operations without shell recipes."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("prepare", "clean"))
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--jobs", default="4")
    args = parser.parse_args()
    if args.action == "prepare":
        if (REPO_ROOT / "subprojects/umtprd").is_dir():
            run("meson", "subprojects", "packagefiles", "--apply", "-j", args.jobs, "umtprd", cwd=REPO_ROOT)
        if (args.build_dir / "meson-private/coredata.dat").is_file():
            run("meson", "setup", "--reconfigure", args.build_dir, cwd=REPO_ROOT)
    else:
        for name in ("host", "aarch64-musl-debug", "aarch64-musl-release"):
            directory = args.build_dir / name
            if (directory / "meson-private/coredata.dat").is_file():
                run("meson", "compile", "-C", directory, "--clean", "-j", args.jobs)


if __name__ == "__main__":
    main()
