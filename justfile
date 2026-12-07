cargo := env("CARGO", "cargo")

test *args:
    {{cargo}} xtask test -- {{args}}

check:
    {{cargo}} check --workspace

preview *args:
    {{cargo}} xtask preview -- {{args}}

fetch *args:
    {{cargo}} xtask fetch {{args}}

packages profile="release":
    {{cargo}} xtask packages --profile "{{profile}}"

kernel *args:
    {{cargo}} xtask kernel {{args}}

uboot *args:
    {{cargo}} xtask uboot {{args}}

uboot-stock-idb *args:
    {{cargo}} xtask uboot --mode stock-idb {{args}}

uboot-spl-ab *args:
    {{cargo}} xtask uboot --mode spl-ab {{args}}

[unix]
flasher:
    {{cargo}} xtask flasher

[windows]
flasher:
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools/flasher/build.ps1 -OutputDirectory "{{justfile_directory()}}/out"

flash-bundle:
    {{cargo}} xtask flash-bundle

rootfs profile="release":
    {{cargo}} xtask rootfs --profile "{{profile}}"

ota profile="release":
    {{cargo}} xtask ota --profile "{{profile}}"

all: fetch packages kernel uboot rootfs ota

clean:
    {{cargo}} xtask clean
