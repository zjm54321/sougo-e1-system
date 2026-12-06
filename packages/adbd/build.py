#!/usr/bin/env python3
"""Meson adapter for the upstream daemon-only CMake target (no Android runtime)."""

import argparse
import hashlib
import os
import shutil
import subprocess
from pathlib import Path

from prepare import HERE, PINS, prepare, fetch


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cc", required=True)
    parser.add_argument("--cxx", required=True)
    parser.add_argument("--strip", required=True)
    parser.add_argument("--profile", choices=("debug", "release"), required=True)
    args = parser.parse_args()
    output = args.output.resolve()
    build = output.parent / "cmake-adbd"
    identity = hashlib.sha256((PINS["ADBD_REV"] + (HERE / "prepare.py").read_text()).encode()).hexdigest()
    source = build / ("source-" + identity)
    if not (source / ".prepared").exists():
        if not (args.source / "vendor/adb/daemon/usb_ffs.cpp").exists():
            fetch(args.source)
        prepare(args.source.resolve(), source)
    flags = "-mcpu=cortex-a35 -DANDROID_HOST_MUSL=1 -ffunction-sections -fdata-sections"
    linker = ("-fuse-ld=lld -Wl,--dynamic-linker=/lib/ld-musl-aarch64.so.1 "
              "-Wl,-z,stack-size=2097152 -Wl,--gc-sections -Wl,--build-id=sha1")
    if args.profile == "release":
        flags += " -flto=thin"
        linker += " -flto=thin"
    subprocess.run([
        "cmake", "-S", str(source), "-B", str(build / "build"), "-G", "Ninja",
        "-DCMAKE_SYSTEM_NAME=Linux", "-DCMAKE_SYSTEM_PROCESSOR=aarch64",
        f"-DCMAKE_C_COMPILER={args.cc}", f"-DCMAKE_CXX_COMPILER={args.cxx}",
        "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_SKIP_RPATH=ON",
        f"-DCMAKE_C_FLAGS={flags}", f"-DCMAKE_CXX_FLAGS={flags}",
        f"-DCMAKE_EXE_LINKER_FLAGS={linker}",
        "-DANDROID_TOOLS_BUILD_ADBD_ONLY=ON", "-DANDROID_TOOLS_ADBD_USB=ON",
        "-DANDROID_TOOLS_ADBD_FULLY_STATIC=OFF", "-DANDROID_TOOLS_USE_BUNDLED_FMT=ON",
        "-DANDROID_TOOLS_PATCH_VENDOR=OFF",
    ], check=True)
    subprocess.run(["cmake", "--build", str(build / "build"), "--target", "adbd",
                    "--parallel", os.environ.get("JOBS", "8")], check=True)
    shutil.copy2(build / "build/vendor/adbd", output)
    subprocess.run([args.strip, str(output)], check=True)
    licenses = {
        "upstream": source / "LICENSE", "adb": source / "vendor/adb/NOTICE",
        "core": source / "vendor/core/NOTICE", "libbase": source / "vendor/libbase/NOTICE",
        "logging": source / "vendor/logging/NOTICE", "fmt": source / "vendor/fmtlib/LICENSE.rst",
        "brotli": source / "vendor/third_party/brotli/LICENSE",
        "lz4": source / "vendor/third_party/lz4/lib/LICENSE",
        "zstd": source / "vendor/third_party/zstd/LICENSE",
    }
    (output.parent / "adbd-licenses.txt").write_text(
        "ADB 36.0.1: " + PINS["ADBD_REPO"] + " @ " + PINS["ADBD_REV"] + "\n\n" +
        "\n\n".join(f"=== {name} ===\n{path.read_text()}" for name, path in licenses.items() if path.exists()))


if __name__ == "__main__":
    main()
