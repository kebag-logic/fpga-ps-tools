# The control firmware's bus layer on Linux: `milan-bus`

The control firmware of milan-fpga reaches the fabric through a small layer of
calls. `package/milan-bus` implements the bus part of that layer on
`/dev/uio0`, so that the same firmware runs as a Linux program on the ARM.
How the window gets into Linux: [README-FABRIC.md](README-FABRIC.md).

It runs the layer's own loop, without a protocol yet. The saved state that ADP,
ACMP and AECP need has its back end: [README-STATE.md](README-STATE.md). The
program does not open it before the first protocol is there.

```
milan-bus --image-without-identity [--seconds N]
milan-bus --image 0123456789abcdef [--seconds N]
```

`--image` is the value that `CHI_BUILD` must have. Images that answer 0 have no
identity: the program says so and goes on only with `--image-without-identity`.
One of the two must be given. With `--seconds` the loop runs for that time on
Linux's clock, which a reset of the fabric does not touch; without it, until a
signal. The last line begins with `GOOD`, `STOP` or `NO WINDOW` (exit
code 0, 1 or 2); wrong options give 64.

## The log

With `--image-without-identity --seconds 1`. This one is put together: the loop on
the fabric's model, with one reset of the datapath, and two first lines with
example values.

```
the loaded fabric file: crc32 11e174a8, 4037704 bytes
real time: SCHED_FIFO priority 60, 1234 KiB of memory locked
read CSR ID
  0x4d494c4e
read CSR VERSION
  0x00030060
read CHI_ID
  0x43480200
read CHI_HOST
  0x00006411
read CHI_BUILD_HI
  0x00000000
read CHI_BUILD_LO
  0x00000000
the image has no identity, going on as told
read CHI_DIR_COUNT
  0x00000004
read CHI_FEATURES
  0x00000000
attached, RST_EPOCH 1
taken out of the mailbox: 0 old event records, 0 old frames
the loop runs, longest wait 12 ms
RST_EPOCH has moved: the datapath was reset; attach 2
GOOD: 98 centiseconds in 1002 ms, 2 attach(es), 198 passes, 99 interrupts, 1 time-outs, rests: 0 held, 0 busy
```

Each word is named before it is read: an access to a fabric that is not there
hangs the ARM, and then the last line tells where. The line on a moved
`RST_EPOCH` comes behind the first pass after it, because the console is slow
and `CHI_HOST_ALIVE` must not wait for it. The last line counts over the whole
run, all attaches together:

| Number | Meaning |
| --- | --- |
| centiseconds, ms | ticks of the mailbox that the loop has counted, and the time on Linux's clock, both from the moment the tick goes on. So the ms hold the two log lines behind it, too: 20 ms each on the board's console. The last tick may not be counted any more: ms / 10, or one less, except that each reset of the datapath costs up to 12 ms |
| attach(es) | 1, and one more for each reset of the datapath |
| passes | turns of the loop, each one a write of `CHI_HOST_ALIVE` |
| interrupts | waits that interrupt 61 ended: about 100 in a second, more with traffic |
| time-outs | waits that only the 12 ms ended. 0 in a healthy run, and 1 for a reset |
| rests | sleeps of the program for the threads below it, see "Time for the others". 0 or very few in a healthy run: a frame that comes just before a wait, behind a wake without work, costs one |

## The parts

```
 milan-bus.c    options, log, the loop of passes; clears an old mailbox (fresh.c)
     |
 ctrl_loop.c, mbx.c                     from milan-fpga, unchanged
     |  mbx_hal_read32/write32/wait     ctrl_plat_io_read32/write32
     v
 bus.c          refuses a wrong use, looks at RST_EPOCH, writes CHI_HOST_ALIVE
     |          (rest.c: time for the threads below)
     |  port.h: load, store, arm, wait_irq, clock_us, sleep_us
     v
 uio.c          /dev/uio0: checks, maps, interrupt        (tests: fabric_model.c)
```

`identity.c` compares the identity words before anything else is touched,
`realtime.c` takes the priority and locks the memory, `report.c` prints.

## What it writes to the fabric

| Register | When |
| --- | --- |
| `CHI_IRQ_ENABLE` | 0 at each attach and at the end; the mailbox's bit at the first pass, when the mailbox is open |
| `CHI_HOST_ALIVE` | one more than before at each pass |
| mailbox `IRQ_ENABLE`, `FILTER_EN`, `TICK_CTL`, `TMR_CMD` | all off at each attach and at the end; then what the loop needs, now the tick alone |
| mailbox `EVT_TAIL`, `RX_TAIL` of each channel | as records are taken |
| mailbox `OWN_EID`, `OWN_MAC` | 0 when the loop opens: no entity yet |

Nothing else: no publication, no face block, no CSR, no frame sent.

## One interrupt

```
 bus_pass        RST_EPOCH moved? -- yes --> attach again: checks, fresh mailbox, loop
    |  no: CHI_HOST_ALIVE + 1
 ctrl_loop_step  serve the rings, move their tails ------> ring empty, line low
    |  nothing left
 mbx_hal_wait    read CHI_IRQ_STATUS     the stores before it have arrived
    |              high, and nothing served since the last wait? -- yes --> sleep 0.5 ms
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
- A wait without a `bus_pass` since the last one is refused, too. The layer's own
  `ctrl_loop_run` knows nothing of `bus_pass` and cannot be used.

## After a kill

Interrupt 61 stays off, or comes once more and is then off. The mailbox keeps
its armed timers, its tick and its records, and the protocols number their
timers from 1 at each start. So `fresh_mailbox` switches every source off and
empties the rings before the loop opens. It leaves the publications and the face
block alone: the datapath plays from them, and the streams go on.

Every signal that can be caught and would end the program lets it give the
fabric back first, Ctrl-Z like Ctrl-C. Faults such as a bus error do not, nor
signals 32 and 33, which the C library keeps for itself. They count as a kill. So
does every `STOP` of a running program: it makes no further access, so the
mailbox stays as it is.

Ctrl-S on its console holds it at its next log line, asleep and with
`CHI_HOST_ALIVE` standing still, until Ctrl-Q.

## Priorities on the ARM

`src/priorities.h` is the one table. The order follows the traffic's: the
streams are the fabric's own, then gPTP and SRP, then ATDECC and MAAP.

| `SCHED_FIFO` | Who |
| --- | --- |
| above 60 | the gPTP program; reserved, no value used yet |
| 60 | the control loop |
| 50 | the kernel's interrupt threads (real-time profile only) |
| none | everything else, also the program's own thread that will write the saved state |

The program changes its own thread only. Open: with the real-time profile the
thread of interrupt 61 stands at 50 beside the network's, so traffic on the
ARM's own port can delay a wake. That is decided with the real-time kernel.

## Time for the others

A thread at 60 that never sleeps keeps everything below it off its CPU, the
shell and the network, too. Two things could make the loop do that:

- A record that the loop sees and does not take, because its module is not ready.
  It holds the line high, and every wait would return at once. Then the loop
  sleeps 0.5 ms instead of arming. It tells this by a high line behind passes that
  served nothing. A frame that comes just before a wait, behind a wake without
  work, looks the same: it is served 0.5 ms later. That is rare and harmless.
- Work without an end, so that the loop never waits. Then it sleeps 0.5 ms for
  each 7.5 ms awake, and never twice in a row.

The layer plans a service step of 20 ms as ten passes, 2 ms each at most. At most
three rests fall into it. **The step of 20 ms is whole for passes up to 1.85 ms, and
takes up to 21.5 ms if passes use their full 2.0 ms. That is accepted for this
program, which has no protocol.** Checks at compile time in `milan-bus.c` hold
both numbers. They count a rest as 0.5 ms; Linux wakes a little later (0.12 ms in
QEMU).

Linux has a brake of its own (`sched_rt_runtime_us`). It is not the answer: it
acts after 950 ms and then takes 50 ms at once, more than two service steps. The
rests give the others its 5 % or more, as long as no pass is longer than 2 ms, so
it should not act. A sleep this short needs the kernel's high resolution timers
(`CONFIG_HIGH_RES_TIMERS`); the program refuses to start when they are coarser
than 1 ms.

## Open

- The step that brings the protocols measures the longest pass on a board, and then
  sets `REST_US` and `BUSY_MOST_US` so that the 20 ms hold. The 21.5 ms are not
  accepted for it in advance.

## Where the sources come from

`milan-bus.mk` names one commit of milan-fpga, the one the fabric was built
from, and the commit of tsn-c-stack that it links to. Buildroot fetches both as
archives from GitHub and compares them with `milan-bus.hash`. Nothing of them
is copied here.

The package's own files are under CERN-OHL-W-2.0, as the layer is. Its text is in
[LICENSES](../LICENSES/CERN-OHL-W-2.0.txt), the same as in milan-fpga. These files
have it, and each says so in its first lines: all in `package/milan-bus/src` and
`scripts/milan-bus`, and `test_milan_bus.py`, `test_milan_bus_qemu.py` and
`test_saved_state.py` in `scripts`.

The saved state also uses files of milan-fpga's `sw/firmware/ctrl_nvm`, which are under
GPL-2.0 or MIT at the user's choice and taken under MIT. Included: `nvm_flash.h`,
`nvm_klj2.h`, `nvm_store.h`, `nvm_shape.h`, `nvm_layout3.h`, `nvm_state.h`. Linked
once the program has the store: `nvm_klj2.c`, `nvm_store.c`. milan-fpga has no MIT text
yet (its issue #1441), so the package brings `package/milan-bus/LICENSE-MIT`.
`nvm_shape.h` also includes `nvm_shape_gen.h`, which milan-fpga's tools generate for the
entity without a licence line; the package's licence list names it with the others.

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
| Each wrong word, map, address and option is refused by name; the wait, a real reset of the datapath, the order of the stores | the same |
| A record that is not taken and work without an end leave time to others; ten passes of 1.85 ms stay in 20 ms; with the tick as its only work the loop never rests | the same |
| ADP killed before every call to the fabric or to Linux in its start, in two cycles and in the cycle that sends, then started again: it announces itself at the right time, and publications and face block are bit for bit as before | the same |
| Faults planted in the back end are caught, each by the case that names it | the same |
| `uio.c` on Linux's real interrupt code: 100 ticks, late, spurious and missing wake, two kills, a second program, how long a rest takes, the real-time priority | on the ARM in QEMU, which has no fabric: loads and stores go to the model |

### On a board

On 2 January 2027, with the fabric built from milan-fpga commit `3ebe2c67` and the
program of sha256
`d599bf1906014313c180e232bd6751b256ca7b3a8620d52c6a33ddcea09d7026`:

- **Four runs of 10 s:** 1004 ticks in 10,049 ms each. Every wait was ended by
  interrupt 61, none by its bound. The program, `/dev/uio0` and `/proc/interrupts`
  counted the same: 1009 three times, then 1010. No rest.
- **Three kills** with SIGKILL, 2550, 3661 and 2697 ms behind the start, at moments
  drawn by chance. No interrupt came in the second after each. The next start found
  16 old event records, took them out and ran as above.
- **After the last run** every source was off and the line low. Linux had logged
  nothing.
- **A log line takes 20 ms on the serial console** (50 pairs, 19.9 to 20.0 ms each):
  Linux, with `CONFIG_HZ=100`, looks only at its own ticks whether the line has left.
  So the two lines behind the start of the tick are 40 of the 10,049 ms.

Not shown:

- A reset of the datapath, a lost interrupt or a run longer than 10 s on a board.
- The order of loads and stores on the real processor. It is read from Linux's
  sources only; no test looks for it.
- The rests under a real flood of frames, and what the threads below then get.
- The longest pause of the loop while the state is being saved, on a board. On a PC:
  [README-STATE.md](README-STATE.md).
- How late a wake is, idle or under load.

## How to change it

| To change | Edit |
| --- | --- |
| addresses, sizes | `src/port.c`, and the places that [README-FABRIC.md](README-FABRIC.md) names |
| what the image must be | `src/identity.c`, `test_bus.cpp` |
| the longest wait | `BUS_WAIT_MOST_MS` in `src/bus.h`, `test_bus.cpp` |
| a priority, the rests | `src/priorities.h` and the texts above |

After an edit in `src/`: `make -C $out milan-bus-rebuild all`. `$out` is
Buildroot's output folder, see [README-RAM.md](README-RAM.md).
