#!/usr/bin/env python3
"""Fetch the pinned daemon-only closure and prepare an unmodified source copy."""

import argparse
import json
import shutil
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
PINS = dict(line.split("=", 1) for line in (HERE.parent.parent / "sources.lock").read_text().splitlines()
            if line and not line.startswith("#"))
VENDORS = json.loads((HERE / "vendor.json").read_text())


def run(*args: str, cwd: Path | None = None) -> str:
    return subprocess.check_output(args, cwd=cwd, text=True).strip()


def fetch(source: Path) -> None:
    """Fetch only eight gitlinks, never the Android framework/graphics closure."""
    if not source.exists():
        run("git", "init", str(source))
        run("git", "-C", str(source), "remote", "add", "origin", PINS["ADBD_REPO"])
        run("git", "-C", str(source), "fetch", "--depth=1", "origin", PINS["ADBD_REV"])
        run("git", "-C", str(source), "checkout", "--detach", PINS["ADBD_REV"])
    if run("git", "-C", str(source), "rev-parse", "HEAD") != PINS["ADBD_REV"]:
        raise ValueError(f"Wrong pinned adbd revision: {source}")
    run("git", "-C", str(source), "submodule", "update", "--init", "--depth=1",
        "--jobs=8", *(item["path"] for item in VENDORS))
    for item in VENDORS:
        if run("git", "-C", str(source / item["path"]), "rev-parse", "HEAD") != item["rev"]:
            raise ValueError(f"Wrong pinned adbd vendor revision: {item['path']}")


def prepare(source: Path, destination: Path) -> None:
    """Apply upstream's musl/standalone patches without modifying source checkouts."""
    shutil.copytree(source, destination, dirs_exist_ok=True, symlinks=True,
                    ignore=shutil.ignore_patterns(".git"))
    for path in destination.rglob("*"):
        if not path.is_symlink():
            path.chmod(path.stat().st_mode | 0o200)
    for vendor in ("adb", "core", "libbase", "logging"):
        for patch in sorted((destination / "patches" / vendor).glob("*.patch")):
            subprocess.run(["patch", "-p1", "--batch", "--forward", "-i", str(patch)],
                           cwd=destination / "vendor" / vendor, check=True)
    main = destination / "vendor/adb/daemon/main.cpp"
    text = main.read_text()
    start = text.index("    bool is_usb = false;")
    end = text.index('    LOG(INFO) << "adbd started";', start)
    # Debug has physical USB root access, not an unauthenticated network listener.
    text = text[:start] + """    if (access(USB_FFS_ADB_EP0, F_OK) != 0) {
        PLOG(FATAL) << "FunctionFS endpoint missing: " << USB_FFS_ADB_EP0;
    }
    usb_init();

""" + text[end:]
    main.write_text(text)
    (destination / ".prepared").write_text(PINS["ADBD_REV"] + "\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", required=True, type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--fetch-only", action="store_true")
    args = parser.parse_args()
    if args.fetch_only or not (args.source / "vendor/adb/daemon/usb_ffs.cpp").exists():
        fetch(args.source)
    if args.output:
        prepare(args.source.resolve(), args.output.resolve())
