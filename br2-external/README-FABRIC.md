# The fabric as seen from Linux on the MYD-Y7Z020

The fabric holds a network switch, and its control registers are for a program
on the ARM. This page says how Linux reaches these registers and how the fabric
calls for the program with an interrupt. Two small programs in the image try
both on a board, before any larger program depends on them:

| Program | For | Writes to the fabric |
| --- | --- | --- |
| [`milan-window`](#the-first-look-milan-window) | are the registers there, and do they read right? | nothing |
| [`milan-irq`](#the-first-interrupts-milan-irq) | does the fabric's interrupt arrive, can it be served, does it come again? | fixed values to three registers, and takes them back; it also empties the event ring |

To run them, start the RAM target with a fabric file as
[README-RAM.md](README-RAM.md) says, log in, and type:

```
milan-window        # first, about 62 s
milan-irq -n 2      # only after a GOOD, below 2 s
milan-irq -n 100    # only after another GOOD, about 2 s
```

The last line says `GOOD`, `STOP` with the reason, or `NO WINDOW`; the exit code
is 0, 1 or 2. Code 3 means that no output was possible, 64 wrong options.
**No last line at all means that the ARM hangs: only a power cycle helps.** So
use them only on a board that may hang. Keep kernel messages off the console
meanwhile (`dmesg -n 1`), or they come between the lines.

The hardware's side of the same agreement is `docs/design/ZYNQ_ARM_HOST.md` in the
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
file that U-Boot loaded. `load_fabric` in the start script writes this record
after the load and the check behind it have gone well, and takes it away when
anything fails. Both programs refuse a window without it.

This takes `CONFIG_UIO`, `CONFIG_UIO_PDRV_GENIRQ` and, on the kernel command
line, `uio_pdrv_genirq.of_id=kebag-logic,milan-chi`.

## The first look: `milan-window`

`milan-window` reads the window and writes nothing: `/dev/uio0` is opened and
mapped read only.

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

```
 fabric                                      Linux on the ARM
 ------                                      ----------------
 a source, for example the tick
   |  puts a record into the event ring
   v
 mailbox: is the ring empty? --IRQ_ENABLE--> chi block --CHI_IRQ_ENABLE--> line high
                                                                             |
                                             kernel: interrupt 61 <----------+
                                               |  switches 61 off, counts it
                                               v
                                             the program wakes in poll()
                                               |  reads the records
 ring empty again, line low <--- EVT_TAIL -----+
                                               |  write 1 to /dev/uio0
                                               v
                                             61 is on again, wait for the next
```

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

## The first interrupts: `milan-irq`

`milan-irq -n N` takes N interrupts (1 to 100) that carry a tick of the
mailbox: while the tick is on, the fabric puts a record into the event ring
every 10 ms. The tick stays inside the fabric.

These are all its writes, in this order:

| Name in the output | Write | Value | For |
| --- | --- | --- | --- |
| W1 | `/dev/uio0` | 1 | switch interrupt 61 on; then 100 ms in which none may come |
| W2 | `EVT_TAIL` (`mbx` `0x064`) | `EVT_HEAD`, just read | empty the ring, until nothing comes any more |
| W3 | `IRQ_ENABLE` (`mbx` `0x00c`) | `0x100` | events only |
| W4 | `CHI_IRQ_ENABLE` (`chi` `0x024`) | 1 | the mailbox only |
| W5 | `TICK_CTL` (`mbx` `0x018`) | 1 | the tick on |
| W6 | `EVT_TAIL` | `EVT_HEAD`, just read | after each interrupt: served |
| W7 | `/dev/uio0` | 1 | after W6: 61 on again. Once more after W11, for a last second in which none may come |
| W8 | `TICK_CTL` | 0 | the way back: the tick off |
| W9 | `CHI_IRQ_ENABLE` | 0 | the way back |
| W10 | `IRQ_ENABLE` | 0 | the way back |
| W11 | `EVT_TAIL` | `EVT_HEAD`, just read | the ring is emptied once more |

- Each write to the fabric goes through `put()`, which has the list of them. Any
  other address or value ends the program before the write. `CHI_RELOAD` is not
  in the list.
- The way back runs after every end: good, stop, time-out, bus error and every
  signal that ends a program, but SIGKILL.
- After a SIGKILL the sources stay on and the line stays high. The kernel takes
  interrupt 61 once more at most and leaves it switched off, so there is no
  storm. That follows from `uio_pdrv_genirq.c`, and
  `scripts/test_milan_irq_qemu.py` shows it in QEMU; no board has. `milan-irq -c`
  then does the way back alone. Another run refuses to start before that.
- The datapath adds records of its own at any time (`AVB_INFO_CHANGED`,
  `COUNTERS_CHANGED`). They are served and counted apart. Any other record
  during the run is a `STOP`.
- Each tick must have a record of its own. When the program is away for 150 ms or
  more, the ring is full and ticks wait; they come later as one record with their
  number. That is a `STOP`.
- It compares its own count with the device's and with `/proc/interrupts`, and
  the ticks with `NOW_MS`. `LOOK` marks the delay from a tick to the program, in
  steps of 1 ms. It is shown and not judged.
- It expects the identity and the capabilities of one build of the mailbox
  (`wanted[]` in its source). Another build is a `STOP` before the first write.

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
  100 MHz holds with the IO PLL as `ps7_init` sets it; the PLL is not read.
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
| a load that fails | stops at the U-Boot prompt, no Linux | `load_fabric` in `ram/boot.cmd`: the node gets its record and is enabled only after `fpga loadb` without an error; U-Boot reports one unless the chip says that it is configured (`zynq_load` in `drivers/fpga/zynqpl.c`) | only with an error at once; not a load that fails half way |
| FCLK0 off or at another rate after the load | the same | `fabric_ready` in `ram/boot.cmd` | yes, with planted register values |
| level shifters closed or a reset left on | the same | the same | yes, the same way |
| node enabled by hand (`run enable_window`), also after a load that failed | both programs say `STOP` before the first read | no record: `cell()` in `window.h` | yes |
| the record written by hand as well | **an access may hang the ARM** | nobody can see that from Linux | no |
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

## What is proven, and what not

On one board, on 2 January 2027, with a fabric built from milan-fpga commit
`3ebe2c67`, one load by U-Boot and one start of Linux. The files came over the
serial console, not by TFTP:

| Run of `milan-window` | The program | The run |
| --- | --- | --- |
| first | `GOOD` | not counted: a line of the kernel (`random: crng init done`) came onto the console between the program's lines, and the rule was that no other line may |
| second, the same Linux, kernel messages kept off the console | `GOOD` | good: 60,000 ms of `NOW_MS` in 60.000 s, 1,000,000 reads in turn, none wrong, slowest 0.239 ms, interrupt 61 never came |

So the ARM reads the window through U-Boot's load, and FCLK0 runs on after Linux
has started. It does not show that the running fabric is the loaded file:
`CHI_BUILD` was 0.

Then `milan-irq` on the same Linux, half an hour after its start. Both runs were
`GOOD`:

| | `-n 2` | `-n 100` |
| --- | --- | --- |
| interrupts, by the program, by `/dev/uio0` and by `/proc/interrupts` | 2, 2, 2 | 101, 101, 101 |
| of them with a tick, with a record of the datapath only | 2, 0 | 100, 1 |
| ticks against `NOW_MS` | 2 in 20 ms | 100 in 1000 ms |
| sources off and line low after the way back, then 1 s without an interrupt | yes | yes |
| `BUS_ERR` of both blocks, `RST_EPOCH`, `MAC_STATUS` | as before | as before |
| delay from a tick to the program, largest | not measured: it prints between | below 1 ms |

Those runs were made with older versions of both programs. Then both were changed,
and the present ones ran once each on the same Linux, 84 minutes after the load.
Both runs were `GOOD`:

| Program in this branch | sha256 | Run |
| --- | --- | --- |
| `milan-window` | `2eb8bf31cd080bf60144fa3d14e68259596da6cb39dd9fad53fb4aa45a7ccdb0` | 60,000 ms of `NOW_MS` in 60.001 s, 1,000,000 reads in turn, none wrong, slowest 0.240 ms, no interrupt in that time |
| `milan-irq -n 100` | `4a4dc6f6c218eefe7bd61830054004123a2e0d3f0c1f7b8e10d1223d4edab834` | 101 interrupts by all three counts, one of them only for a record of the datapath; 100 ticks in 100 records and 1000 ms; sources off and line low after the way back; largest delay below 1 ms |

A build with another compiler or in another folder may give other sums. The older
versions had `76ec52a0...` and `8d90e3b3...`. What the present `milan-irq` does
differently, and what of it the board has shown:

- It reads where the ring ends before it reads the time. The other order could end
  a good run with a false `STOP`. That never came on the board.
- It stops when a full ring has put several ticks into one record. The older one
  could say `GOOD` there. No run on the board had such a record.
- It takes the way back after the signals 32 to 64 too. None was sent on the board.

So interrupt 61 comes from the fabric to a program, is served, and comes again
after the program has switched it on. The link and gPTP at the other end of the
cable did not notice. The delay is a first look on an idle Linux without the
real-time profile ([README-RT.md](README-RT.md)), and no limit that one may
count on.

In QEMU: the node, the three maps, that both programs accept them and stop at
the first value (QEMU reads 0 there), and that a program with the steps of "The
interrupt" gets interrupt 61, also when it was raised before the program
started. `milan-irq` runs there too, with a model of the fabric beside it, against
Linux's own interrupt code. The tests raise the input of the interrupt controller
themselves: QEMU has no fabric.

On a PC, against the same model: `milan-irq` as a whole, with planted faults, and
its way back from every place and after every signal.

Not proven on a board yet:

- any write but those of `milan-irq`, and an interrupt from another source than
  the event ring
- the way back after a stop or a signal, and `milan-irq -c`: on a board only the
  one after a good run was seen
- a load that fails half way, and the start script's own way with TFTP
- the time from an interrupt to a program under load, or over more than 100 ticks

## How to change it

| To change | Edit | It affects |
| --- | --- | --- |
| address, size, interrupt | `board/myd-y7z020/ram/dts/`, the same values in `scripts/test_ram_qemu.py` and `package/milan-window/` | every program that uses `/dev/uio0`; the fabric must change with it |
| the name in `compatible` | `board/myd-y7z020/ram/dts/` and `of_id` in `board/myd-y7z020/ram/boot.cmd` | without the same name in both there is no `/dev/uio0` |
| what `milan-irq` writes | `put()` in its source, `right_store()` in `scripts/milan_irq_model.c`, then `scripts/test_milan_irq.py` | the fabric |
| what `milan-window` reads | `regs[]` in its source, then `scripts/test_milan_window.py` | its verdict |
| FCLK0, MIO7 | `ps7_init_*` and `dts/` in `board/myd-y7z020/`; the rate also in `fabric_ready` in `ram/boot.cmd` | the fabric, the USB PHY and the card image |
