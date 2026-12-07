# E1 mainline RAUC A/B and one-shot Minimal Mode.
mmc dev 0 0
if test -z "${BOOT_ORDER}"; then setenv BOOT_ORDER "A B"; fi
if test -z "${BOOT_A_LEFT}"; then setenv BOOT_A_LEFT 3; fi
if test -z "${BOOT_B_LEFT}"; then setenv BOOT_B_LEFT 3; fi
setenv e1_order "A B"
if test "${BOOT_ORDER}" = "B A" || test "${BOOT_ORDER}" = "B"; then setenv e1_order "B A"; fi
setenv e1_minimal
if test "${e1_mode}" = "minimal"; then
    setenv e1_minimal 1
    setenv e1_mode normal
    if saveenv; then echo "E1: one-shot Minimal Mode"; else rockusb 0 mmc 0; exit; fi
fi
for BOOT_SLOT in ${e1_order}; do
    if test "${BOOT_SLOT}" = "A"; then setenv slot a; setenv rauc_left ${BOOT_A_LEFT};
    else setenv slot b; setenv rauc_left ${BOOT_B_LEFT}; fi
    if test "${rauc_left}" -gt 0; then
        if part number mmc 0 boot_${slot} rauc_bootpart; then
            if test "${e1_minimal}" != "1"; then
                setexpr BOOT_${BOOT_SLOT}_LEFT ${rauc_left} - 1
                if saveenv; then echo "RAUC: trying ${BOOT_SLOT}"; else rockusb 0 mmc 0; exit; fi
            fi
            if ext4load mmc 0:${rauc_bootpart} ${kernel_addr_r} /Image &&
               ext4load mmc 0:${rauc_bootpart} ${fdt_addr_r} /rk3308-e1.dtb; then
                setenv bootargs "earlycon=uart8250,mmio32,0xff0c0000 console=ttyFIQ0 quiet loglevel=3 vt.global_cursor_default=0 root=PARTLABEL=rootfs_${slot} rw rootwait rauc.slot=${BOOT_SLOT}"
                if test "${e1_minimal}" = "1"; then
                    setenv bootargs "${bootargs} init=/opt/e1/bin/minimal maxcpus=1"
                else
                    if wdt dev ff1e0000 && wdt start 60000; then echo "RAUC: watchdog armed";
                    else echo "RAUC: watchdog unavailable"; rockusb 0 mmc 0; exit; fi
                fi
                booti ${kernel_addr_r} - ${fdt_addr_r}
                wdt stop
            fi
        fi
    fi
done
echo "RAUC: no bootable slot; entering Loader"
rockusb 0 mmc 0
