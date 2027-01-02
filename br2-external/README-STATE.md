# Saved state in a file: `saved_state.c` in `milan-bus`

The control firmware keeps names, bindings and formats over a power cut. Its store,
`nvm_store.c` of milan-fpga, writes them to a flash chip through a port of five
calls, `nvm_flash.h`. On the ARM a file takes the chip's place. The store is
unchanged; this is the port.

**State of things:** the port is built for the ARM and tested on a PC. `milan-bus`
does not open the file yet: the store needs the entity's generated shape (the numbers
of its streams, names and the like, from which the size of a save follows) and the
owners of the values, and both come with the first protocol.

## One save

There are two slots, A and B. A save is one **container**: a head, all values and a
CRC-32, written from a slot's start. Say that A holds the last save.

```
 control loop, priority 60                 worker, no priority           slot B in the file
 -------------------------                 -------------------           ------------------
 erase(B)          memory, give job ---->  write 64 KiB of ff            anything
 busy: 1 ... 0  <------------------------  written
 program(page)     memory, give job ---->  write 256 bytes               anything
 busy: 1 ... 0  <------------------------  written         (each page)
 program(last page)                 ---->  write, then sync
 busy: 1 1 1 1     the loop goes on          ... seconds, if need be     anything
                                           read B from the disk and
                                           compare it with memory
 busy: 0        <------------------------  it is the same                the new save, whole
 read back         from memory; from now on B counts
```

- **Old or new, never a mix.** Nothing writes to A meanwhile, and A had its own sync.
  A cut leaves B whole, or its CRC-32 refuses it (a wrong mix passes once in 2^32).
- **The loop never waits for the disk,** nor for the worker: a job is handed over
  with an atomic word and a semaphore, without a lock. `read` answers from memory.
- **One sync for each save,** at the container's last page. A sync for each page
  would be as safe and cost 15 to 57 syncs. The rule is `ends_a_save` in
  `saved_state.c`. A store that only appends records needs another one.
- **A save counts when the disk has shown it.** The store's own check reads memory. So
  after the sync the worker reads the container with `O_DIRECT` and compares. A disk
  that wrote something else and reported success fails that save, by name in the log.
  (A card can still answer from a memory of its own.)
- **A start reads the disk, not Linux's memory:** first a sync, then a read with
  `O_DIRECT`. Linux may hold a save whose sync failed or never came. Taken for good,
  the next save would erase the only slot that the disk really has.
- **Not every file system does that.** Some take `O_DIRECT` and answer from memory. The
  start asks Linux (`statx`, `STATX_DIOALIGN`) and refuses a file where Linux does not
  say that such a read reaches the disk.
- **An error of the sync is an error of the whole save.** The store then writes all
  of the slot again, from the erase on.

## The file

659,456 bytes: one page that says what the file is (`head -1` shows it), then the
store's journal, two slots of 320 KiB. On the board its place will be
`/data/state/milan-saved-state`, on the partition that both system slots share.
The program makes it at its first start.

| Case | What happens; each has its line in the log |
| --- | --- |
| missing | made: written and synced as `.new`, then renamed. A cut leaves no file or a whole one |
| its folder is missing, or the disk is full | refused; no half file stays |
| too short, too long, not ours, for another journal | refused, and not touched |
| read-only, no permission, not a plain file | refused |
| a file system that may read memory for the disk | refused. Tried: ext4 as Linux mounts it and xfs are taken; ext4 with `data=journal` and tmpfs are refused |
| its name cannot be brought to the disk | refused, at each start: else a cut could still take the whole file |
| full, read-only or broken later, or it cannot be read after the sync, or holds other bytes than were written | that save counts as failed. The store tries three times, then gives the change up until the next one. The old save stays; if only the sync or the read after it failed, the disk may hold the new one whole, too, and the next start takes that: old or new, never a mix |

Where there is no file yet, the new one is made before the file system is asked. One
that is refused then keeps that new, empty file.

A refused file stops the program, with the reason. That is right for the bench. A
product must decide whether it starts on its defaults instead and reports that.

**What can still be lost.** One sector that the disk cannot read, anywhere in the file,
also in the slot that does not count, stops the program at its start. And a change is
safe only once it is saved, while the answer to the controller goes out before that. A
stop of the program drops a save that has begun, but for the one write that runs, and
waits for that one as long as the disk holds it. A reboot command does not ask the
store at all. So a change that was answered with success is lost if the stop or the
reboot comes before its save has ended: usually within seconds, on a disk that holds
its writes a minute or more. The old state is then still whole.

## Time

**The store waits 30 s** for an erase and for a page, `SAVED_STATE_LIMIT_MS` in
`saved_state.h`. For a flash chip it is 3.5 s and 50 ms, too short for a disk. A
build must put the value into the store's generated header
(`MILAN_NVM_ERASE_TIMEOUT_MS`, `MILAN_NVM_PROGRAM_TIMEOUT_MS`); with another one
`store_layout.h` does not compile. If the disk holds a write for longer, the log says
for how long once the write has ended. Whether the store has tried again or given the
change up by then, only the store knows: the program that has it must log that
(`abandoned` in `nvm_store_status`).

**The worker's own share,** the look at the disk included, measured with `scripts/milan-bus/measure_saved_state.c`:

1x1 and 8x8 are two of milan-fpga's entities, with one and with eight streams each way.

| Container | File system | Last page until the disk has shown the save: median, 99 % below, longest | All of a save: writes, sync and look |
| --- | --- | --- | --- |
| 3,444 bytes (1x1) | ext4 | 2.7, 24.8, 219.8 ms | 4.0, 26.2, 221.2 ms |
| | xfs | 2.2, 28.2, 32.4 ms | 3.2, 29.3, 33.4 ms |
| 14,240 bytes (8x8) | ext4 | 2.9, 20.1, 25.3 ms | 8.5, 25.7, 30.9 ms |
| | xfs | 2.3, 27.0, 311.9 ms | 6.6, 31.3, 316.2 ms |

Two runs of 300 saves each, the worse value of the two. These are a PC's figures and
not a card's: an NVMe disk that other programs kept busy meanwhile, which makes the
long ones, processor cores 12 % busy with other work, ext4 in a virtual machine on
that disk. Of this, the look at the disk takes 0.05 ms for the small container and
0.2 ms for the large one (medians on xfs, in turns with a build without it). A card
may take far longer, for both.

**The requirement of 0.5 s** from a change to the disk (NFR-REL-03) **is not shown to
be kept.** The store itself waits 0.1 s before it saves a binding and 1 s for
anything else. Then it takes one step each 10 ms, and the smallest shape's save has
about 100 steps: about 1 s before the disk has its say. That way is milan-fpga's
issue #876.

**In the loop itself** an erase fills 64 KiB of memory in one call, some tens of
microseconds, which the store's own bound for a step does not know.

## The parts

| File in `package/milan-bus/src` | Duty |
| --- | --- |
| `saved_state.c` | the five calls: memory, limits, which write ends a save |
| `state_writer.c` | the one thread that waits for the disk and asks it for each save: no priority, no signals |
| `state_file.c` | the file: make, check, read, write, sync |
| `store_layout.h` | the journal's and the container's size from the store's own headers; refuses a build in which the store's files have another shape |

The program that has the store, later:

```c
struct saved_state_layout layout;
const struct nvm_flash *flash;
const char *why = store_layout(&layout);

if (!why)
	why = saved_state_open(path, &layout, &flash);
if (why)
	stop("%s", why);
nvm_store_boot(flash, &owners);
```

From milan-fpga's `sw/firmware/ctrl_nvm` it includes `nvm_flash.h`, `nvm_klj2.h`,
`nvm_store.h`, and through them `nvm_shape.h`, `nvm_layout3.h` and `nvm_state.h`. The
program that has the store will also link `nvm_klj2.c` and `nvm_store.c`. All are under
GPL-2.0 or MIT at the user's choice, and taken under MIT. milan-fpga has no MIT text
and these files no copyright line yet (its issue #1441); the package brings the text,
`package/milan-bus/LICENSE-MIT`, with the holder of that repository's other files.
`nvm_shape.h` also includes `nvm_shape_gen.h`, which milan-fpga's tools generate for the
entity. They write no licence line into it; the package's licence list names it with
the files it belongs to.

## Tests

```
scripts/test_saved_state.py -m MILAN-FPGA-CHECKOUT
```

| Shown, on a PC | How |
| --- | --- |
| The store's own test files, unchanged, pass through this port in the same number as without it, for five shapes | the store's media model lies under the file, with its torn writes, hangs and refusals. Where a test damages what was written, for the store to find, the worker's own look is off from that fault until the next power-on: in 50 of the 652 tests, for 410 of the 62,896 pages that it reads back. Each run counts them |
| Old or new at a cut before each write and each sync, from 0, 1 and 2 used slots, and the next save works | a model of the disk: each sector of 512 bytes that no sync has covered is old or new, alone, in rows and by chance |
| The same when the program is killed there or inside a write of 64 KiB, started again and then cut in its next save; and after a sync that failed and wrote some sectors and others not | the model keeps Linux's memory and the disk apart |
| One failed write among good ones, and a disk that writes something else and reports success: that save counts as failed, and the old one stays | the same model |
| The loop's ticks come each 10 ms and no pass reaches 20 ms while the disk holds a write or a sync for 3 and 29 s, or the worker's look for 3 s; the save counts only behind it. 40 s: given up, the time in the log, and the next change is saved | the loop of milan-fpga's bus layer (`sw/firmware/ctrl`), the store and this port, on the model's time |
| Each case of the table above | the model; made, read again, no permission, a folder or a pipe in the file's place also on a PC's own file system |
| Faults planted in the package are caught, each by the case that names it | |

The store's tests of read errors: the call `read` of this port has none, since it
answers from memory, so there the test adds the model's error. The port's own reads of
the disk, at the start and after each sync, have error cases of their own. The port for
the SPI flash and the codec alone do not use this port and are not run again.

Once by hand, in a virtual machine: on ext4, as Linux mounts it, a start reads the disk
even when Linux's memory holds something else. With `data=journal` the same read gave
memory; there, and on tmpfs, the start refuses the file. On xfs only Linux's word was
taken, on a PC.

Not shown:

- Anything on a board or a card: how long a sync takes there, a real power cut, the
  loop's pause beside it.
- A card that damages blocks which it was not writing. No test on a PC shows that.
- A file system that does not write in place, such as btrfs: there a full disk can
  stop a later save, too.

Not checked by the code, or by no test:

- A disk that asks for more than 4,096 bytes at a time in a direct read is refused at
  the start, but no test has one.
- The file is opened twice by its name, to write and to read past memory. That both are
  the same file is not checked; nobody else changes it while the one program runs.
- The file's folder must be readable for the program, not only searchable, or each start
  is refused: it is opened for its sync.
