# Sogou E1 board port

`rk3308-sogou-e1.dts` includes the 6.12 BSP SoC description. Panel command bytes,
timings, reset GPIO, backlight, PMIC battery data, keys and board GPIOs follow
`ref_lvgl2.0_rk-kernel.dts`, cross-checked against `stock_rk-kernel.dts`.
The MCU driver patch makes the absent panel enable GPIO optional. Touch reset
is also supplied as unnamed `gpios`, which the 6.12 ST1232 driver actually reads.
Vibrator and key LED default off. Bluetooth uses Rockchip rfkill and UART4
(`hciattach`/`btattach` userspace), not a competing serdev child.

## AC107 serial wiring is unverified

Both supplied trees have AC107 at I2C1 0x36, but neither provides a working
AC107 sound-card/CPU-DAI link. The stock I2S1 mode0 pinmux conflicts with the
display. The candidate links the AC107 to I2S1 mode1 (GPIO1_B4 MCLK, B5 BCLK,
B7 LRCK, C5 SDI), using only the 8-bit LCD data bus required by format 0x101c
instead of claiming unused LCD d8..d17. This mapping **requires continuity or
hardware capture verification**. It is not established by the supplied trees.
Do not interpret successful compilation as confirmation of all eight mics.

RAM is the stock usable 0x00200000 + 0x1fe00000 bytes (512 MiB physical minus
the firmware's low 2 MiB); the SoC reserved-memory ramoops node is preserved
at 0x110000/960 KiB, with CMA 8 MiB. Pstore block support has no default block
device, avoiding accidental writes to a firmware/rootfs partition.
