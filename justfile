work_dir := env("SOGOU_WORK_DIR", justfile_directory() / ".work")
out_dir := env("SOGOU_OUT_DIR", justfile_directory() / "out")
build_dir := env("SOGOU_BUILD_DIR", justfile_directory() / "build")
jobs := env("JOBS", "4")
export SOGOU_WORK_DIR := work_dir
export SOGOU_OUT_DIR := out_dir
export SOGOU_BUILD_DIR := build_dir
export JOBS := jobs
native_file := env("SOGOU_MESON_NATIVE_FILE", "cross/native-clang.ini")
cross_file := env("SOGOU_MESON_CROSS_FILE", "cross/aarch64-linux-musl-clang.ini")

alias build-packages := packages
alias build-kernel := kernel
alias build-uboot := uboot
alias build-rootfs := rootfs
alias pack-ota := ota
alias build-all := build

default:
    @python3 tools/build/meson_tree.py --help

[group('metadata')]
version profile="debug":
    @python3 tools/build/version.py --profile "{{profile}}" --format json

[group('metadata')]
next-tag:
    @python3 tools/build/version.py --field next_tag

# Fetch pinned BSP trees; Meson owns the C dependency wraps.
[group('build')]
fetch:
    python3 tools/build/fetch_sources.py

[private]
_setup profile:
    python3 tools/build/meson_tree.py prepare --build-dir "{{build_dir}}/aarch64-musl-{{profile}}" --jobs "{{jobs}}"
    meson setup --reconfigure "{{build_dir}}/aarch64-musl-{{profile}}" --native-file "{{native_file}}" --cross-file "{{cross_file}}" --prefix=/ --libdir=lib -Dprofile="{{profile}}" -Dbuild_id= -Denable_host_tests=false -Denable_asan_ubsan=false -Denable_firmware=true

[group('build')]
test:
    python3 tools/build/meson_tree.py prepare --build-dir "{{build_dir}}/host" --jobs "{{jobs}}"
    meson setup --reconfigure "{{build_dir}}/host" --native-file "{{native_file}}" -Dprofile=debug -Dbuild_id= -Denable_host_tests=true -Denable_asan_ubsan=true -Denable_firmware=false
    meson compile -C "{{build_dir}}/host" -j "{{jobs}}"
    meson test -C "{{build_dir}}/host" --num-processes 1 --print-errorlogs

# LLVM 23.1.5/musl; release uses ThinLTO.
[group('build')]
packages profile="debug": (_setup profile)
    meson compile -C "{{build_dir}}/aarch64-musl-{{profile}}" -j "{{jobs}}" packages
    meson install -C "{{build_dir}}/aarch64-musl-{{profile}}" --destdir "{{out_dir}}" --no-rebuild --strip

[group('firmware')]
kernel profile="debug": (_setup profile)
    meson compile -C "{{build_dir}}/aarch64-musl-{{profile}}" -j "{{jobs}}" kernel

[group('firmware')]
uboot profile="debug": (_setup profile)
    meson compile -C "{{build_dir}}/aarch64-musl-{{profile}}" -j "{{jobs}}" uboot

# Meson stages packages and orders kernel completion before Alpine rootfs.
[group('firmware')]
rootfs profile="debug": (_setup profile)
    meson compile -C "{{build_dir}}/aarch64-musl-{{profile}}" -j "{{jobs}}" rootfs

[group('firmware')]
ota profile="debug": (_setup profile)
    meson compile -C "{{build_dir}}/aarch64-musl-{{profile}}" -j "{{jobs}}" ota

[group('firmware')]
build profile="debug": fetch (_setup profile)
    meson compile -C "{{build_dir}}/aarch64-musl-{{profile}}" -j "{{jobs}}" ota

# Clean only configured Meson build trees; preserve staged firmware/BSP inputs.
[group('build')]
clean:
    python3 tools/build/meson_tree.py clean --build-dir "{{build_dir}}" --jobs "{{jobs}}"
