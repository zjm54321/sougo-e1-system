work_dir := env("SOGOU_WORK_DIR", justfile_directory() / ".work")
out_dir := env("SOGOU_OUT_DIR", justfile_directory() / "out")
build_dir := env("SOGOU_BUILD_DIR", justfile_directory() / "build")
jobs := env("JOBS", "4")
export SOGOU_WORK_DIR := work_dir
export SOGOU_OUT_DIR := out_dir
export SOGOU_BUILD_DIR := build_dir
export JOBS := jobs
native_file := env("SOGOU_MESON_NATIVE_FILE", "cross/native-clang.ini")
cross_file := env("SOGOU_MESON_CROSS_FILE", "cross/aarch64-linux-clang.ini")

alias packages := build-packages
alias kernel := build-kernel
alias uboot := build-uboot
alias rootfs := build-rootfs
alias ota := pack-ota

# List the portable two-tier build entry points.
default:
    @just --list

# Print automatic firmware metadata for debug or release.
[group('metadata')]
version profile="debug":
    @scripts/version.sh --profile "{{profile}}" --format json

# Print the next daily auto-incremented tag.
[group('metadata')]
next-tag:
    @scripts/version.sh --field next_tag

# Fetch only pinned BSP trees into SOGOU_WORK_DIR; Meson fetches C dependencies.
[group('build')]
fetch:
    scripts/fetch-sources.sh

# Native LLVM 23 build, ASan/UBSan instrumentation, and all host tests.
[group('build')]
test:
    meson setup --reconfigure "{{build_dir}}/host" --native-file "{{native_file}}" -Dprofile=debug -Dbuild_id= -Denable_host_tests=true -Denable_asan_ubsan=true
    meson compile -C "{{build_dir}}/host" -j "{{jobs}}"
    meson test -C "{{build_dir}}/host" --num-processes 1 --print-errorlogs

# Cross-build all native packages with LLVM 23/LLD; release uses ThinLTO.
[group('build')]
build-packages profile="debug":
    meson setup --reconfigure "{{build_dir}}/aarch64-{{profile}}" --native-file "{{native_file}}" --cross-file "{{cross_file}}" --prefix=/ --libdir=lib -Dprofile="{{profile}}" -Dbuild_id= -Denable_host_tests=false -Denable_asan_ubsan=false
    meson compile -C "{{build_dir}}/aarch64-{{profile}}" -j "{{jobs}}"
    meson install -C "{{build_dir}}/aarch64-{{profile}}" --destdir "{{out_dir}}" --no-rebuild --strip

# Tier 2: board kernel and modules.
[group('firmware')]
build-kernel:
    scripts/build-kernel.sh

# Tier 2: board U-Boot.
[group('firmware')]
build-uboot:
    scripts/build-uboot.sh

# Build the Debian root filesystem using the staged package tree.
[group('firmware')]
build-rootfs profile="debug":
    scripts/build-rootfs.sh --profile "{{profile}}"

# Pack an OTA-only artifact.
[group('firmware')]
pack-ota profile="debug":
    scripts/pack-ab-images.sh --profile "{{profile}}" --ota-only

# Build in explicit sequential order, starting from source fetch.
[group('firmware')]
build-all profile="debug": fetch (build-packages profile) build-kernel build-uboot (build-rootfs profile) (pack-ota profile)

# Human-facing complete build from pinned source inputs.
[group('firmware')]
build profile="debug": (build-all profile)

# Remove only the repository's default build/ and out/ directories.
[group('build')]
clean:
    rm -rf --one-file-system -- build out
