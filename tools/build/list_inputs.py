#!/usr/bin/env python3
"""Enumerate maintained source files for native Meson depend_files tracking."""

import argparse
from pathlib import Path


def main() -> None:
    """List files recursively, without traversing links or Python cache trees."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("paths", nargs="+", type=Path)
    args = parser.parse_args()
    result: set[Path] = set()
    for path in args.paths:
        if path.is_file() or path.is_symlink():
            result.add(path.absolute())
        else:
            result.update(item.absolute() for item in path.rglob("*")
                          if (item.is_file() or item.is_symlink())
                          and "__pycache__" not in item.parts and item.suffix != ".pyc")
    print("\n".join(str(path) for path in sorted(result)))


if __name__ == "__main__":
    main()
