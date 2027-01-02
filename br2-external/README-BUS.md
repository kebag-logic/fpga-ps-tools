# The control firmware's bus layer on Linux: `milan-bus`

The control firmware of milan-fpga reaches the fabric through a small layer of
calls. `package/milan-bus` implements the bus part of that layer on
`/dev/uio0`, so that the same firmware runs as a Linux program on the ARM.
How the window gets into Linux: [README-FABRIC.md](README-FABRIC.md).

It runs the layer's own loop, without a protocol yet. ADP, ACMP, AECP and the
rest follow when the saved state has a back end, too.

```
milan-bus --image-without-identity [--seconds N]
milan-bus --image 0123456789abcdef [--seconds N]
```

`--image` is the value that `CHI_BUILD` must have. Images that answer 0 have no
identity: the program says so and goes on only with `--image-without-identity`.
One of the two must be given. The last line begins with `GOOD`, `STOP` or
`NO WINDOW` (exit code 0, 1 or 2); wrong options give 64.

## The parts

```
 milan-bus.c    options, log, the loop of passes; clears an old mailbox (fresh.c)
     |
 ctrl_loop.c, mbx.c                     from milan-fpga, unchanged
     |  mbx_hal_read32/write32/wait     ctrl_plat_io_read32/write32
     v
 bus.c          refuses a wrong use, looks at RST_EPOCH, writes CHI_HOST_ALIVE
     |  port.h: load, store, arm, wait_irq
     v
 uio.c          /dev/uio0: checks, maps, interrupt        (tests: fabric_model.c)
```

`identity.c` compares the identity words before anything else is touched,
`realtime.c` takes the priority and locks the memory, `report.c` prints.

## One interrupt

```
 bus_pass        RST_EPOCH moved? -- yes --> attach again: checks, fresh mailbox, loop
    |  no: CHI_HOST_ALIVE + 1
 ctrl_loop_step  serve the rings, move their tails ------> ring empty, line low
    |  nothing left
 mbx_hal_wait    read CHI_IRQ_STATUS     the stores before it have arrived
    |            write 1 to /dev/uio0    interrupt 61 on
    |            poll, 12 ms at most <-- line high: Linux counts it, switches 61 off
    |            read RST_EPOCH          moved: no more access until attached again
    +--> bus_pass
```

- The line is a level. A record that comes between serving and arming wakes the
  program at once. Waking without work is harmless, the loop looks at the rings.
- If an interrupt is lost, the wait ends after 12 ms: longer than the tick
  (10 ms), and with a pass still inside the loop's service step of 20 ms.
- While the ring is full the fabric merges ticks into one record. The loop adds
  up its `COUNT`.
- Order: Linux maps the window uncached and strongly ordered, and each access is
  one 32-bit load or store. So a record's words arrive before its doorbell.
- Every access is refused, with its name, before the checks, after `RST_EPOCH`
  has moved, outside the blocks, and for `CHI_RELOAD`. The mailbox has its own
  calls; the other two blocks cannot be reached through them, nor it through
  theirs.

## After a kill

Interrupt 61 stays off, or comes once more and is then off. The mailbox keeps
its armed timers, its tick and its records, and the protocols number their
timers from 1 at each start. So `fresh_mailbox` switches every source off and
empties the rings before the loop opens. It leaves the publications and the face
block alone: the datapath plays from them, and the streams go on.

Every signal that can be caught and would end the program lets it give the
fabric back first. Faults such as a bus error do not, nor signals 32 and 33,
which the C library keeps for itself. They count as a kill.

## Priorities on the ARM

`src/priorities.h` is the one table. The order follows the traffic's: the
streams are the fabric's own, then gPTP and SRP, then ATDECC and MAAP.

| `SCHED_FIFO` | Who |
| --- | --- |
| above 60 | the gPTP program; reserved, no value used yet |
| 60 | the control loop |
| 50 | the kernel's interrupt threads (real-time profile only) |
| none | everything else |

The program changes its own thread only. Open: with the real-time profile the
thread of interrupt 61 stands at 50 beside the network's, so traffic on the
ARM's own port can delay a wake. That is decided with the real-time kernel.

## Where the sources come from

`milan-bus.mk` names one commit of milan-fpga, the one the fabric was built
from, and the commit of tsn-c-stack that it links to. Buildroot fetches both as
archives from GitHub and compares them with `milan-bus.hash`. Nothing of them
is copied here. The package's own files carry CERN-OHL-W-2.0, as the layer does.

For a newer commit: change both numbers and the hashes, then run the tests. They
refuse a checkout that is not that commit or has changes.

**When a hash differs** although the commit is the same, do not just take the
new sum. GitHub makes the archive anew and may pack it differently. Unpack it and
compare every file with `git ls-tree -r` of the commit in a clone (names, modes,
contents). Only if all are equal, write the new sum. Otherwise the content is not
the commit's: do not build it.

## Tests

```
scripts/test_milan_bus.py -m MILAN-FPGA-CHECKOUT
scripts/test_milan_bus_qemu.py -m MILAN-FPGA-CHECKOUT -c ARM-COMPILER -p MILAN-BUS IMAGES LOGS
```

| Shown | How |
| --- | --- |
| The layer's own tests of ADP, ACMP, MAAP, loop and driver pass through `bus.c` in the same number as without it | on a PC, on the layer's model of the fabric |
| Each wrong word, map, address and option is refused by name; the wait, the epoch, the order of the stores | the same |
| ADP killed before every call to the fabric or to Linux in its start, in two cycles and in the cycle that sends, then started again: it announces itself at the right time, and publications and face block are bit for bit as before | the same |
| Faults planted in the back end are caught, each by the case that names it | the same |
| `uio.c` on Linux's real interrupt code: 100 ticks, late, spurious and missing wake, two kills, a second program, the real-time priority | on the ARM in QEMU, which has no fabric: loads and stores go to the model |

Not shown:

- Nothing of it has run on a board.
- The longest pause of the loop while the state is being saved. That part of the
  requirement comes with the saved state's back end.
- How late a wake is under load. That is measured on the board.

## How to change it

| To change | Edit |
| --- | --- |
| addresses, sizes | `src/port.c`, and the places that [README-FABRIC.md](README-FABRIC.md) names |
| what the image must be | `src/identity.c`, `test_bus.cpp` |
| the longest wait | `BUS_WAIT_MOST_MS` in `src/bus.h`, `test_bus.cpp` |
| a priority | `src/priorities.h` and the table above |

After an edit in `src/`: `make -C $out milan-bus-rebuild all`.
