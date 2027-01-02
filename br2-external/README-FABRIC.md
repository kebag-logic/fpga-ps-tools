# The fabric as seen from Linux on the MYD-Y7Z020

How Linux on the ARM reaches the control host interface in the fabric. The
hardware's side of the same agreement is `docs/design/ZYNQ_ARM_HOST.md` in the
milan-fpga repository; it fixes the addresses, the interrupt and the clock.
Today only the RAM target ([README-RAM.md](README-RAM.md)) has this part.

## The register window

The device tree has one node for it, `milan-chi@90000000`, compatible
`kebag-logic,milan-chi`. The kernel's generic UIO driver shows it as
`/dev/uio0` with three maps, never the whole window:

| Map | Name | Address | Size |
| --- | --- | --- | --- |
| 0 | `csr` | `0x90000000` | 64 KiB |
| 1 | `mbx` | `0x90100000` | 32 KiB |
| 2 | `chi` | `0x90120000` | 4 KiB |

Map number N with `mmap` at offset N x 4096.

The node also carries `fabric-crc32` and `fabric-size`: crc32 and length of the
file that U-Boot loaded. The start script writes them in the line that enables
the node.

This takes `CONFIG_UIO`, `CONFIG_UIO_PDRV_GENIRQ` and, on the kernel command
line, `uio_pdrv_genirq.of_id=kebag-logic,milan-chi`.

## The first look: `milan-window`

`milan-window` reads the window and says `GOOD`, `STOP` with the reason, or
`NO WINDOW`. Without such a last line there is no verdict. It writes nothing:
`/dev/uio0` is opened and mapped read only.

1. Before the first read it checks name, address, size and offset of the three
   maps, that there is no fourth, that `/dev/uio0` is this device, and that the
   node has the record of a load.
2. It prints each register's name before the first read of it, so after a hang
   the last line names the read.
3. For 60 s it compares `NOW_MS` with the ARM's clock (0.1 %), then it reads
   1,000,000 times in turn and prints the slowest read.
4. IDs must have their fixed values; `VERSION`, `CHI_BUILD` and `RST_EPOCH` must
   not change; changes of `MAC_STATUS` are counted; no interrupt may come.

It prints `CHI_BUILD` and the record of the loaded file. The two are not bound
to each other: nothing in it proves that the running fabric is that file.

## The interrupt

IRQF2P[0]: GIC interrupt 61, level, active high, `<0 29 4>` in the node.
Interrupt 62 stays free for a second block.

The kernel switches the interrupt on when it finds the node, before any program
runs (`__uio_register_device` in `drivers/uio/uio.c` requests it). Opening or
mapping `/dev/uio0` does not touch it. If the line is high at the start, the
kernel takes the interrupt once and switches it off.

1. Open `/dev/uio0` and `write` a 32-bit 1 to it. The kernel switches the line
   off at every interrupt and only this write switches it on again, so a
   program that ended before its last write leaves the next one waiting for
   ever.
2. After a load every mask is 0. Enable the source in `mbx` or `csr`, and its
   bit in `CHI_IRQ_ENABLE`.
3. Serve what is pending already.
4. Wait with `poll` and a time-out. When an interrupt came, `read` 4 bytes.
5. Serve every enabled source, until the line is low, also after a time-out.
   Then `write` a 32-bit 1 again and go to step 4.

## Load first, then read

One access before a whole load has ended hangs the ARM and the debugger;
nothing on the way has a time-out.

- U-Boot loads the fabric, whole and last. A partial load does not switch the
  level shifters. Linux never loads it.
- The node is `disabled` in the device tree file. The start script enables it
  only after a successful load, so a start without a fabric has no
  `/dev/uio0`.
- Behind the load the script checks that the level shifters are open, that no
  reset goes to the fabric, and that FCLK0 is at 100 MHz and not throttled.
  Open level shifters alone say nothing: SPL opens them before any load.
- The script cannot tell what it loaded. Any complete file for the XC7Z020
  enables the window, also one without the bus port, and then the first access
  hangs. A file that was cut short should stop the script with `Timeout wait
  for FPGA to config`; that is read in U-Boot's source, not tried.
- No new load while Linux runs. For a new fabric, start again.
- `RST_EPOCH` (`csr`, offset `0x720`) changes when the datapath was reset. A
  program attaches again when it changes, and after every load, even if the
  value is the same.

What a wrong start does:

| Start | Result | Why | Shown in QEMU |
| --- | --- | --- | --- |
| no fabric file | no `/dev/uio0`, `NO WINDOW`, nothing read | the node stays `disabled` (`ram/dts/xilinx/zynq-myd-y7z020-ram.dts`) | yes |
| a load that fails | stops at the U-Boot prompt, no Linux | `load_fabric` in `ram/boot.cmd`: the node is enabled only after `fpga loadb` without an error; U-Boot reports one unless the chip says that it is configured (`zynq_load` in `drivers/fpga/zynqpl.c`) | only with an error at once; not a load that fails half way |
| FCLK0 off or at another rate after the load | the same | `fabric_ready` in `ram/boot.cmd` | yes, with planted register values |
| level shifters closed or a reset left on | the same | the same | yes, the same way |
| node enabled by hand, without the record | `milan-window` says `STOP` before the first read | `cell()` in `milan-window.c` | no, in the test on a PC |
| FCLK0 off or level shifters closed after Linux has started | **an access hangs the ARM** | no program can see it before. Nothing in this image does it: FCLK0 stays claimed, and Linux has no driver that loads a fabric | no |

## Clock and pins that Linux must leave alone

- FCLK0 clocks the fabric at 100 MHz. SPL starts it. Bit 0 of `fclk-enable`
  in the device tree keeps it claimed when Linux stops unused clocks. Do not
  change its parent, dividers or throttle.
- MIO7 is the reset of the fabric's Ethernet PHY, active low, shared with the
  USB PHY. The ARM's set-up pulses it once; then the GPIO hog
  `usb-pl-phy-reset-n` in the device tree holds it high.

`ps7_init` needs no change for the bus port (M_AXI_GP1) or the interrupt. The
fabric design must connect both; `design_1.hwh` here does not.

## Not proven yet

QEMU shows the node, the three maps, that `milan-window` accepts them and stops
at the first value (QEMU reads 0 there), and that a program with the steps above
gets interrupt 61, also when it was raised before the program started. The test
raises the input of the interrupt controller itself: QEMU has no fabric. The
first test on a board has to show:

- `milan-window` says `GOOD` after U-Boot's load
- two interrupts in Linux: the second one shows that the line was armed again

## How to change it

| To change | Edit | It affects |
| --- | --- | --- |
| address, size, interrupt | `board/myd-y7z020/ram/dts/`, the same values in `scripts/test_ram_qemu.py` and `package/milan-window/` | every program that uses `/dev/uio0`; the fabric must change with it |
| the name in `compatible` | `board/myd-y7z020/ram/dts/` and `of_id` in `board/myd-y7z020/ram/boot.cmd` | without the same name in both there is no `/dev/uio0` |
| what `milan-window` reads | `regs[]` in its source, then `scripts/test_milan_window.py` | its verdict |
| FCLK0, MIO7 | `ps7_init_*` and `dts/` in `board/myd-y7z020/`; the rate also in `fabric_ready` in `ram/boot.cmd` | the fabric, the USB PHY and the card image |
