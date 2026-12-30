# Linux from RAM on the MYD-Y7Z020

This target starts Linux without the SD card and cannot write the card, the
eMMC or the QSPI flash. It is for tests on the bench: a debugger loads U-Boot
into RAM, and U-Boot fetches everything else by TFTP over the processor's own
network port. After a reset or a power cycle nothing is left of it.

The SD card image ([README-RAUC.md](README-RAUC.md)) is a separate target. Both
start from the same kernel and U-Boot options; this one then takes the storage
drivers out. The start scripts are separate.

## How it works

1. With the boot mode set to JTAG, the debugger loads SPL (`u-boot-spl`) into
   on-chip RAM and runs it to `board_init_r`. SPL has set up the DDR memory by
   then. The debugger puts `u-boot.img` at `0x10000000` and lets SPL go on.
2. SPL starts U-Boot from that address. Its environment is the built-in one,
   at every start.
3. U-Boot gets its addresses by DHCP and fetches the start script `boot.scr`.
   Without a DHCP server, type at the prompt:
   `setenv ipaddr <board>; setenv serverip <server>; boot`
   The MAC address is random at each start; `setenv ethaddr <address>` before
   `boot` fixes it.
4. The start script fetches the kernel, the device tree and the RAM file
   system, then the fabric image, and loads the fabric. The fabric is last
   because a debugger reset clears it. After a complete load the script
   enables the fabric's register window in the device tree.
5. Linux starts. Log in as root on the serial console, 115200 baud.

If a file is missing or the fabric does not load, U-Boot stops at its prompt.
To start without a fabric: `setenv fabric none; boot`. The register window
stays disabled then, because an access to a missing fabric hangs the ARM.

Only U-Boot loads the fabric, and only as a whole: a complete load switches
the level shifters and resets between ARM and fabric. Linux has no driver to
load one. For a new fabric, start again.

After a kernel panic the ARM halts and the fabric keeps running. The card
image restarts after 5 seconds instead, which would clear the fabric.

## The register window

After a load the fabric's registers appear as `/dev/uio0`.
[README-FABRIC.md](README-FABRIC.md) says how to use them, and what Linux must
leave alone.

## Build

```
make -C bsp/rootfs O=<output dir> BR2_EXTERNAL=<repository>/br2-external myd_y7z020_ram_defconfig
make -C <output dir>
```

It needs no RAUC keys. The TFTP server serves `<output dir>/images`, with the
fabric image added as `fabric.bit`:

| File | Carried by |
| --- | --- |
| `u-boot-spl`, `u-boot.img` | debugger |
| `boot.scr`, `zImage`, `zynq-myd-y7z020-ram.dtb`, `rootfs.cpio.gz`, `fabric.bit` | network |

## Test

```
br2-external/scripts/check-ram-target.sh <output dir>
br2-external/scripts/test_ram_qemu.py <output dir>/images <log dir>
```

The first checks both configurations and the start script for anything that
could write a store. The second starts the target in QEMU up to a shell, once
without and once with the register window. QEMU does not prove DHCP, the
network in Linux, a fabric, an access to its registers, or its interrupt.

## How to change it

| To change | Edit | It affects |
| --- | --- | --- |
| packages, console, login | `configs/myd_y7z020_ram_defconfig` | this target |
| kernel options | `board/myd-y7z020/ram/linux.fragment` | this target |
| U-Boot options | `board/myd-y7z020/ram/uboot.fragment` | this target |
| the fabric's register window | see [README-FABRIC.md](README-FABRIC.md) | programs that use `/dev/uio0` |
| files to fetch, kernel arguments | `board/myd-y7z020/ram/boot.cmd` | this target |
| device tree | `board/myd-y7z020/ram/dts/` | this target |
| `linux.fragment`, `uboot.fragment`, `dts/`, `ps7_init_*` in `board/myd-y7z020/` | the same | both targets: test the card image too |

A new driver for a card or flash belongs in the card's files only. If one gets
in here, `check-ram-target.sh` fails.
