# Sogou E1 native Windows x64 safe flasher

**Never writes stock IDB LBA 34..0x1FFF. No erase or upgrade-loader opcode exists.**
This folder contains an offline-validated implementation, not a live-device flash test.

## Prepare

1. Run `python gen_gpt.py` (Python 3.11+, standard library only). This generates
   Debian GPTs, byte-exact stock GPT slices, zeroed misc/log images and plans.
   `--backup PATH` selects another read-only stock backup directory.
2. Supply **raw** firmware images in `images/uboot.img`, `images/boot.img`, and
   `images/rootfs.img`. These are external build outputs, not generated here.
   Maximum sizes are 2 MiB, 20 MiB, and 30,936,120,832 bytes respectively.
   Debian plan moves the original 64 MiB OEM image to LBA 0xE800, clears misc/log,
   preserves stock trust, and commits GPT last (backup before primary).
3. Keep the packaged exact stock DDR V1.29 and nolimit usbplug RAM binaries next
   to the executable. Their proven SHA256 values are hard-coded in the client.
4. Install the Windows x64 `rockusb.sys` driver and connect **only one** E1.

Compile in Windows PowerShell:

```powershell
& "$env:WINDIR\Microsoft.NET\Framework64\v4.0.30319\csc.exe" /nologo /platform:x64 /optimize+ /target:exe /reference:System.Web.Extensions.dll /out:rk_safe_flasher.exe rk_safe_flasher.cs
.\rk_safe_flasher.exe --plan .\plans\test_valid.json --dry-run
.\rk_safe_flasher.exe --plan .\plans\test_reject_idb.json --dry-run
```

The valid test exits 0; the IDB test exits 2. Test plans are **offline-only**;
never use them with `--flash`. Dry-run never enumerates or opens USB, never
uploads RAM binaries, and never resets. `build_gpt: true` builds the Debian GPT
in memory, compares it with the supplied generator output and validates its CRCs.

## One-click launchers

- `点我刷入_Debian13新固件.bat` → `flash_debian13.ps1`
- `点我恢复_原厂固件备份.bat` → `restore_stock.ps1`

Launchers perform a no-USB preflight first, then require two exact typed
confirmations. Shut down E1 and hold **Volume+** while plugging USB to enter
Loader. Do not unplug during writes/readback. Live progress, native logs,
launcher transcripts and the fully resolved plan are saved to `flash_logs/`.

PowerShell accepts `-ImageDirectory PATH` (Debian), `-BackupDirectory PATH`,
`-Plan PATH`, `-DryRun`, `-VerifyAll`, and `-Reboot`. Default is **no reboot**:
after the success message, unplug USB and power on manually. With a failure,
do not boot partially written firmware; inspect logs and retain Loader/Maskrom
recovery access. There are no automatic write retries.

## Plan contract and verification

`version: 1`, `total_sectors: 60620800`, `entries: [...]`. Entry fields:
`name`, `kind` (`partition`, `gpt_primary`, `gpt_backup`), `image`, `start_lba`,
optional `sectors`, `max_sectors`, `sha256`, and `allow_trust` (strict boolean).
LBAs/counts accept unsigned JSON integers or `"0x..."` strings. Unknown keys,
overlaps, invalid GPTs, wrong capacity and sparse images fail closed.

Writes cover only the image rounded up to 512 bytes (zero final padding);
unused partition space is not erased. Explicit `sectors` must match that length.
Files stay open with Windows write sharing denied throughout preflight/flash.
GPT writes must be the exact 34-sector primary and 33-sector backup pair with
matching arrays/disk GUID, valid signatures, headers and CRC32. Every final
64 KiB write rechecks the hard-coded safety guard. READ_FLASH_INFO must report
exactly 60620800 sectors before the first eMMC write.

All regions <=64 MiB and all non-rootfs regions receive full SHA256 readback,
including padding. Large `rootfs` receives SHA256 verification of first/last
16 MiB plus 32 deterministic, evenly spaced 64 KiB chunks. `--verify-all`
selects full SHA256 readback for every written sector. Sampled verification
is reported as sampled, not as a full-region digest.

## Stock rollback limitation

The stock manifest **did not back up sdcard (27.01 GiB)**. Rollback restores
the exact stock primary/backup GPT and all nine backed-up stock partitions,
including explicitly authorized original trust, while leaving IDB untouched.
It cannot recover the original sdcard filesystem/files overwritten by Debian.
Stock GPT is sliced from `raw/00_head_4MiB_mbr_gpt_idb.bin` and the manifest's
actual tail file `raw/99_tail_1MiB_backup_gpt_lba0x39CF800.bin` (the differently
named `.img` reference is absent). The full head/IDB backup is **never** a write
entry. No live flashing was performed during implementation or validation.
