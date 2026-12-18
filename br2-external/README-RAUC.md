# RAUC A/B update on the MYD-Y7Z020 SD card

This document describes the RAUC A/B update scheme on the SD card of the MYIR
MYD-Y7Z020 board (Zynq-7020). The card carries two root file system slots. A
failed update falls back to the other slot automatically.

## Boot flow

The board boots in this order: BootROM, then U-Boot SPL (BOOT.BIN on the FAT
partition p1), then U-Boot (u-boot.img), then boot.scr, the boot chooser
script, then Linux. The boot chooser picks one of the two slots and loads that
slot's kernel and device tree.

## Card layout

The card uses an MBR partition table, because the BootROM reads partition 1.
The image is 3577 MiB in total, so it fits any card sold as 4 GB.

| Offset or partition | Size | Content |
| --- | --- | --- |
| 0x000000 | - | MBR |
| 0x0C0000 | 128 KiB | U-Boot environment, copy 1 (not a partition) |
| 0x0E0000 | 128 KiB | U-Boot environment, copy 2 (not a partition) |
| p1 | 128 MiB | FAT32: BOOT.BIN (SPL), u-boot.img, boot.scr |
| p2 | 1 GiB | ext4: RAUC slot A (root file system + /boot/zImage, dtb) |
| p3 | 1 GiB | ext4: RAUC slot B (same content as A at first) |
| p4 | 1400 MiB | ext4: /data (writable state, RAUC status, bundles) |

## U-Boot environment

The U-Boot environment is raw and redundant. It lives on the SD card (mmc0),
never on the eMMC and never on the QSPI.

- Copy 1 is at 0xC0000. Copy 2 is at 0xE0000. Each copy is 128 KiB.
- The image ships both copies erased (0xff). On the first boot U-Boot starts from its
  default environment, the Xilinx board code adds its run-time variables, and
  boot.scr saves the result. Writing the image again resets the boot state.
- Linux reads and writes it with fw_printenv and fw_setenv (libubootenv).
- The Linux config is /etc/fw_env.config. It lists both copies on
  /dev/mmcblk0 and must match the U-Boot build settings.
- U-Boot patch 0001 makes the SPL boot the card first even when the boot-mode
  straps read Quad-SPI.
- U-Boot patch 0002 makes U-Boot keep the environment on the card in that
  case too.

## Boot chooser

boot.cmd runs at every boot. It is the slot chooser. It works step by step:

1. Set defaults if the variables are missing: BOOT_ORDER is "A B",
   BOOT_A_LEFT is 3, BOOT_B_LEFT is 3.
2. Walk through BOOT_ORDER. The first slot with tries left is chosen.
3. Choosing a slot costs one try: BOOT_A_LEFT or BOOT_B_LEFT is reduced by 1.
   The chosen slot is partition 2 (A) or partition 3 (B).
4. If no slot has tries left, both slots get 3 tries again, the environment is
   saved, and the board resets.
5. Save the environment (saveenv) so the reduced try counts survive a reset.
6. Read the PARTUUID of the chosen partition.
7. Build the kernel command line: console=ttyPS0,115200 earlycon,
   root=PARTUUID of the slot, rootfstype=ext4, rootwait, ro, panic=5,
   rauc.slot=A or B.
8. Load /boot/zImage and the device tree from the chosen slot and boot them.
9. If the slot has no /boot/zImage or no device tree, its tries are set to 0,
   the environment is saved, and the board resets. The next boot then uses the
   other slot.

## Root file system and /data

The root file system is read-only. Each slot holds its kernel and device tree
in /boot. The FAT partition p1 is mounted read-only on /bootfs.

/data is partition p4, ext4, and writable. It holds:

- RAUC status in /data/rauc.
- dhcpcd and seedrng state in /data/state. The links are made by
  post-build.sh. The directories are made at boot by /etc/init.d/S00datadirs.
- The update bundles, in /data/bundles.

At the end of every boot, /etc/init.d/S99rauc-mark-good runs
"rauc status mark-good". This resets the booted slot's tries to 3. A slot that
never reaches this script loses one try per boot.

## RAUC configuration

RAUC uses two root file system slots, A and B. The system.conf on the board
is this:

```
# RAUC on the MYD-Y7Z020 SD card: two root file system slots, A and B.
# U-Boot's boot script (boot.cmd) chooses the slot with BOOT_ORDER and
# BOOT_<slot>_LEFT and passes rauc.slot=<A|B> on the kernel command line.
[system]
compatible=myir-myd-y7z020
bootloader=uboot
boot-attempts=3
data-directory=/data/rauc
bundle-formats=-plain
# The root file system is read-only: mount bundles and slots below /run (tmpfs)
mountprefix=/run/rauc

[keyring]
path=/etc/rauc/keyring.pem
# The board has no RTC and often no network time: it starts in 1970. Check
# certificates against the time the bundle was signed, not the system clock.
use-bundle-signing-time=true

[slot.rootfs.0]
device=/dev/mmcblk0p2
type=ext4
bootname=A

[slot.rootfs.1]
device=/dev/mmcblk0p3
type=ext4
bootname=B
```

- The compatible string is myir-myd-y7z020. Only verity bundles are accepted:
  bundle-formats=-plain.
- The keyring is /etc/rauc/keyring.pem.
- There is no D-Bus service. The rauc command works on its own.
- The board has no RTC and starts in 1970 without network time. With
  use-bundle-signing-time, certificates are checked against the bundle's
  signing time instead of the system clock.
- The root file system is read-only, so RAUC mounts bundles below /run/rauc
  (mountprefix).

## Keys

A key directory holds three files:

- ca.cert.pem. This goes into the image as the keyring.
- dev.cert.pem and dev.key.pem. These sign the bundles.

Create a development set with:

```
br2-external/scripts/gen-dev-keys.sh <dir>
```

Never put keys in the repository. The build records the key directory only in
the output directory's `.config`.

## Building

Build with the key directory and an output directory:

```
RAUC_KEY_DIR=<dir> br2-external/configure.sh <output dir>
make -C <output dir>
```

The build output lands in <output dir>/images:

- myir-z7020-rauc.img, the SD card image, plus .bmap and .sha256.
- myir-myd-y7z020-<version>.raucb, the update bundle.
- test-bad-<version>.raucb, for testing the fallback only. Its init exits, so
  the kernel panics.
- bundles.sha256.

## Updating a board

Both bundles are on the card in /data/bundles. Install a bundle on the board:

```
rauc install <bundle>
reboot
```

RAUC writes the inactive slot. It sets BOOT_ORDER to put that slot first and
gives the slot 3 tries. After the reboot, check the state:

```
rauc status --detailed
fw_printenv BOOT_ORDER BOOT_A_LEFT BOOT_B_LEFT
```

## Testing the fallback

The build makes test-bad-<version>.raucb for this test only. Install it like a
normal bundle. Its init exits, so the kernel panics and the board resets after
5 seconds (panic=5).

A slot that fails 3 times in a row is skipped. U-Boot then boots the other
slot. A working slot that reaches mark-good gets its tries back to 3, so the
board stays on the good slot.

## Not covered yet

- A hang without a panic is not reset, because no watchdog is started.
- The Ethernet PHY interrupt is not in the device tree; the link is polled.
- nftables is installed, but no ruleset is loaded.
