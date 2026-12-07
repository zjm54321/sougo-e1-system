# Mainline U-Boot (`v2026.10`) for RK3308 E1

Built natively through `cargo xtask uboot` (LLVM/Clang + LLD):

- **Stock-IDB mode** (`just uboot-stock-idb`): preserves the factory IDB (`DDR V1.29` + Boot1) and packs Mainline U-Boot into Rockchip legacy `LOADER  ` format (`uboot.img`).
- **Mainline SPL A/B mode** (`just uboot-spl-ab`): builds `u-boot-spl.bin` + `idbloader.img` + dual-slot `u-boot.itb` FIT (stock BL31 + U-Boot + control DTB) for unattended RAUC A/B updates with 60s `dw_wdt` hardware rollback.

See `docs/ARCHITECTURE.md` and `docs/HARDWARE.md` for boot contracts, offline charging, and hardware quirks.
