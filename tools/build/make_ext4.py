#!/usr/bin/env python3
"""Populate ext4 inside one fakeroot Python lifetime, with explicit image owners."""

import argparse
import os
from pathlib import Path

from common import run


def own_tree(root: Path, uid: int, gid: int) -> None:
    """Set image ownership without following symlinks outside the staging tree."""
    os.chown(root, uid, gid, follow_symlinks=False)
    for directory, directories, files in os.walk(root, followlinks=False):
        for name in directories + files:
            os.chown(Path(directory) / name, uid, gid, follow_symlinks=False)


def main() -> None:
    """Normalize root and user ownership and invoke native mke2fs."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--stage", required=True, type=Path)
    parser.add_argument("--image", required=True, type=Path)
    parser.add_argument("--label", required=True)
    args = parser.parse_args()
    own_tree(args.stage, 0, 0)
    if (args.stage / "home/sogou").is_dir():
        for name in ("home/sogou", "Sogou-E1", "recordings"):
            if (args.stage / name).is_dir():
                own_tree(args.stage / name, 1000, 1000)
    extra = ["-O", "^orphan_file,^metadata_csum_seed,^metadata_csum,^64bit"] if args.label.startswith("BOOT_") else []
    run("mke2fs", "-F", "-t", "ext4", "-b", "4096", "-L", args.label, "-m", "0", *extra,
        "-E", "lazy_itable_init=0,lazy_journal_init=0", "-d", args.stage, args.image)


if __name__ == "__main__":
    main()
