# Linux from RAM on the MYD-Y7Z020

This target starts Linux without the SD card. The steps on this page do not
write the card, the eMMC or the QSPI flash, and its U-Boot and Linux have no
driver for them. Register writes typed at U-Boot's prompt still could: do not
try them.

It is for tests on the bench: a debugger loads U-Boot into RAM, and U-Boot
fetches everything else by TFTP over the ARM's own network port. As long as SW1
says JTAG, nothing of it is left after a reset or a power cycle.

The SD card image ([README-RAUC.md](README-RAUC.md)) is a separate target. Both
start from the same kernel and U-Boot options; this one then takes the storage
drivers out. The start scripts are separate.

## Before you start: SW1

With SW1 on "SD card", power-on starts the card, and the card's start script
writes to it, before a debugger is attached.

1. Switch the power off. Set SW1 to JTAG: switch 1 OFF, switch 2 ON. The table
   is in [bsp/README.md](../bsp/README.md), "JTAG Booting".
2. Switch the power on and read `0xF800025C` over the debugger. It must be 0.
   If not, switch the power off and correct SW1. Load nothing before it is 0.

If SPL still says `Unsupported boot mode selected`, SW1 is wrong. SPL then asks
for a reset: **do not reset**, that can start the card. Switch the power off and
correct SW1.

## Build

In a fresh clone, from its top folder. No RAUC keys are needed.

```
git submodule update --init bsp/rootfs
out=$PWD/build-ram          # must be an absolute path
make -C bsp/rootfs O=$out BR2_EXTERNAL=$PWD/br2-external myd_y7z020_ram_defconfig
make -C $out
br2-external/scripts/check-ram-target.sh $out
```

| File in `$out/images` | Carried by |
| --- | --- |
| `u-boot-spl.bin`, `u-boot.img` | debugger |
| `u-boot-spl` | nobody: it only tells addresses, and does not start |
| `boot.scr`, `zImage`, `zynq-myd-y7z020-ram.dtb`, `rootfs.cpio.gz` | network |
| `fabric.bit`, which you add | network |

`fabric.bit` is a whole Vivado bitstream (`.bit`, not `.bin`) for the XC7Z020.
It comes from the milan-fpga repository, built for this board with the ARM as
control host. Without one, start with `fabric none` as below.

## Start

1. Connect the debugger, the serial console (115200 baud) and the ARM's own
   network socket. The sockets LINK1 and LINK2 belong to the fabric and do not
   work here. (Names from the schematic, not yet checked on the board.)
2. Let a TFTP server serve `$out/images`. U-Boot takes its address and the
   server's by DHCP. The DHCP server must answer by unicast, as most do: U-Boot
   never sees a broadcast answer.
3. Start OpenOCD, with the file for your JTAG cable as `CABLE`:

   ```
   openocd -f CABLE -f target/zynq_7000.cfg -c "target create zynq.ahb mem_ap -dap zynq.dap -ap-num 0" -c init
   ```

   and find the address of `board_init_r`; it changes with each build:

   ```
   $out/host/bin/arm-linux-nm $out/images/u-boot-spl | grep board_init_r
   ```

4. Type in OpenOCD's console (`telnet localhost 4444`), with full paths:

   ```
   zynq.ahb mdw 0xF800025C                    ;# must show 0, see "SW1"
   targets zynq.cpu0
   halt
   load_image <images>/u-boot-spl.bin 0 bin   ;# into on-chip RAM, entry address 0
   bp <address of board_init_r> 4 hw
   resume 0                                   ;# SPL sets up the DDR memory
   wait_halt
   rbp all
   load_image <images>/u-boot.img 0x10000000 bin
   resume                                     ;# SPL starts U-Boot
   ```

5. U-Boot counts down 3 seconds. Leave it alone, and it fetches `boot.scr` and
   starts. Press a key within the 3 seconds to get its prompt instead:

   | To | Type at the prompt |
   | --- | --- |
   | start without a fabric | `setenv fabric none; boot` |
   | start without a DHCP server | `setenv ipaddr <board>; setenv serverip <server>; boot` |
   | keep one MAC address (it is random at each start) | `setenv -f ethaddr <address>; boot` |

6. Linux starts. Log in as `root`, without a password.

The start script fetches the kernel, the device tree and the RAM file system,
then the fabric, and loads it. The fabric is last because a debugger reset
clears it. Only after a complete load does the script enable the fabric's
register window in the device tree: an access to a missing fabric hangs the ARM.

Fetching files by TFTP has been tried with QEMU's server, but not on a board.
RAM boot has been checked on a board using debugger loading for the first
loaders and serial transfers for Linux. That does not validate this TFTP path.

## If it does not start

| You see | It means |
| --- | --- |
| `Unsupported boot mode selected` | SW1 is wrong: power off, do not reset, see "SW1" |
| `SPL: failed to boot from all boot devices` | `u-boot.img` is not in RAM at 0x10000000. It asks for a reset too: power off, do not reset, start again |
| `tftpserverip/serverip has to be set` | no DHCP answer: no network, or the server answers by broadcast. Type the addresses |
| `TFTP error`, then the prompt | the file is not on the server, or the server does not answer |
| the row of `#` stands still | the server stopped half way, and U-Boot waits for ever. Press Ctrl-C and type `boot` |
| `Command 'loadb' failed` | not a whole `.bit` file for the XC7Z020 |
| `Fabric not ready` | the file was loaded, but the level shifters, a reset or FCLK0 are not as the fabric needs them. Power off |

In all these cases Linux does not start. This target writes nothing. But if SW1
was wrong, the card may have started before and written.

Only U-Boot loads the fabric, and only as a whole: a complete load switches
the level shifters and resets between ARM and fabric. Linux has no driver to
load one. For a new fabric, start again from the debugger.

After a kernel panic the ARM halts and the fabric keeps running. The card
image restarts after 5 seconds instead, which would clear the fabric.

## The register window

After a load the fabric's registers appear as `/dev/uio0`, and `milan-window`
says whether they are right. `milan-irq` takes the first interrupts from it.
[README-FABRIC.md](README-FABRIC.md) says how to use them, and what Linux must
leave alone.

`milan-bus` runs the control firmware's own loop on that window, without a
protocol yet: [README-BUS.md](README-BUS.md), with its tests.

## Test

```
br2-external/scripts/check-ram-target.sh $out
br2-external/scripts/test_ram_qemu.py $out/images <log dir>
br2-external/scripts/test_milan_window.py
br2-external/scripts/test_milan_irq.py
br2-external/scripts/test_milan_irq_qemu.py $out <log dir>
```

The first looks at the build: drivers, commands, device tree and start script
against a list of what could reach a store, and whether the images belong to
this build and to the board's files in this repository. After a build that was
stopped half way, run `make -C $out` again first: for U-Boot the check does not
notice it.

The second starts the images in QEMU with a card, an eMMC and a flash attached,
and compares their content afterwards. One start is without a fabric. In the
other two the fabric does not load, because QEMU has none. In one of them the
window is then enabled by hand, and both programs must refuse. In the last one the
test runs the script's `load_fabric` without the load itself, and follows
README-FABRIC.md up to two interrupts.

The third needs no build. It tries `milan-window` on the PC against files, one
planted fault at a time.

The fourth needs none either. It runs `milan-irq` against a model of the event
ring, the tick and the interrupt (`scripts/milan_irq_model.c`), with planted
faults, and stops it at every store, load and system call: each time the sources
must be off and the ring empty afterwards. It can use the mailbox model of the
milan-fpga repository instead. Then give it three folders of that repository, with
its submodules: `sw/firmware/ctrl/host`, `sw/firmware/ctrl/mbx` and
`third_party/tsn-c-stack/include`.

The fifth takes the build's compiler and images. `milan-irq` and the same model run
on the ARM in QEMU, and the interrupt goes through Linux's own code.

Not proven by QEMU: DHCP, the network in Linux, a fabric and its load, the
script's own way on after a good load, an access to the registers, the
interrupt's way from the fabric to the ARM, the second CPU, the debugger's
steps, and the PHY reset on MIO7.

## How to change it

| To change | Edit | It affects |
| --- | --- | --- |
| packages, console, login | `configs/myd_y7z020_ram_defconfig`, then its `make` line above | this target |
| kernel options | `board/myd-y7z020/ram/linux.fragment` | this target |
| U-Boot options | `board/myd-y7z020/ram/uboot.fragment` | this target |
| files to fetch, kernel arguments | `board/myd-y7z020/ram/boot.cmd` | this target |
| device tree | `board/myd-y7z020/ram/dts/` | this target |
| the fabric's register window | see [README-FABRIC.md](README-FABRIC.md) | programs that use `/dev/uio0` |
| `linux.fragment`, `uboot.fragment`, `dts/`, `ps7_init_*` in `board/myd-y7z020/` | the same | both targets: test the card image too |

A plain `make` does not notice an edit of `boot.cmd`, of a device tree or of
`ps7_init_*`. This rebuilds all of them:

```
make -C $out host-uboot-tools-rebuild uboot-rebuild linux-rebuild all
```

A new driver for a card or flash belongs in the card's files only.
`check-ram-target.sh` fails for the drivers, commands and device tree nodes in
its lists, not for one they do not name: add it there.
