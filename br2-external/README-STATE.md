# Saved state in a file: `saved_state.c` in `milan-bus`

The control firmware keeps names, bindings and formats over a power cut. Its store,
`nvm_store.c` of milan-fpga, writes them to a flash chip through a port of five
calls, `nvm_flash.h`. On the ARM a file takes the chip's place. The store is
unchanged; this is the port.

**State of things:** the port is built for the ARM and tested on a PC. `milan-bus`
does not open the file yet: the store needs the entity's generated shape and the
owners of the values, and both come with the first protocol.

## One save

There are two slots, A and B. Say that A holds the last save.

```
 control loop, priority 60                 worker, no priority           slot B in the file
 -------------------------                 -------------------           ------------------
 erase(B)          memory, give job ---->  write 64 KiB of ff            anything
 busy: 1 ... 0  <------------------------  written
 program(page)     memory, give job ---->  write 256 bytes               anything
 busy: 1 ... 0  <------------------------  written         (each page)
 program(last page)                 ---->  write, then sync
 busy: 1 1 1 1     the loop goes on          ... seconds, if need be     anything
 busy: 0        <------------------------  the sync has ended            the new save, whole
 read back         from memory; from now on B counts
```

- **Old or new, never a mix.** Nothing writes to A meanwhile, and A had its own sync.
  A cut leaves B whole, or its CRC-32 refuses it (a wrong mix passes once in 2^32).
- **The loop never waits for the disk,** nor for the worker: a job is handed over
  with an atomic word and a semaphore, without a lock. `read` answers from memory.
- **One sync for each save,** at the container's last page. A sync for each page
  would be as safe and cost 15 to 57 syncs. The rule is `ends_a_save` in
  `saved_state.c`. A store that only appends records needs another one.
- **A start reads the disk, not Linux's memory:** first a sync, then a read with
  `O_DIRECT`. Linux may hold a save whose sync failed or never came. Taken for good,
  the next save would erase the only slot that the disk really has.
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
| read-only, no permission, not a plain file, a file system without `O_DIRECT` | refused |
| full, read-only or broken later | that save fails, the old one stays. The store tries three times, then gives the change up until the next one |

A refused file stops the program, with the reason. That is right for the bench. A
product must decide whether it starts on its defaults instead and reports that.

## Time

**The store waits 30 s** for an erase and for a page, `SAVED_STATE_LIMIT_MS` in
`saved_state.h`. For a flash chip it is 3.5 s and 50 ms, too short for a disk. A
build must put the value into the store's generated header
(`MILAN_NVM_ERASE_TIMEOUT_MS`, `MILAN_NVM_PROGRAM_TIMEOUT_MS`); with another one
`store_layout.h` does not compile. If the disk holds a write for longer, the log
says so, and whether the change was given up.

**The worker's own share,** measured with `scripts/milan-bus/measure_saved_state.c`:

| Container | File system | Last page until it is on the disk: median, 99 % below, longest | All writes of a save and its sync |
| --- | --- | --- | --- |
| 3,444 bytes (1x1) | ext4 | 2.3, 2.5, 5.4 ms | 3.7, 3.9, 6.7 ms |
| | xfs | 2.0, 9.4, 10.0 ms | 3.0, 10.5, 11.1 ms |
| 14,240 bytes (8x8) | ext4 | 2.3, 11.1, 26.6 ms | 7.9, 16.6, 32.2 ms |
| | xfs | 1.9, 5.7, 22.7 ms | 6.2, 10.0, 27.1 ms |

Two runs of 300 saves each, the worse value of the two. These are a PC's figures and
not a card's: an NVMe disk that other programs used, too, the processor cores free of
other work, ext4 in a virtual machine on it. A card may take far longer.

**The requirement of 0.5 s** from a change to the disk (NFR-REL-03) **is not shown to
be kept.** The store itself waits 0.1 s before it saves a binding and 1 s for
anything else, and then takes one step each 10 ms. That way is milan-fpga's issue
#876.

## The parts

| File in `package/milan-bus/src` | Duty |
| --- | --- |
| `saved_state.c` | the five calls: memory, limits, which write ends a save |
| `state_writer.c` | the one thread that waits for the disk: no priority, no signals |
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

## Tests

```
scripts/test_saved_state.py -m MILAN-FPGA-CHECKOUT
```

| Shown, on a PC | How |
| --- | --- |
| The store's own test files, unchanged, pass through this port in the same number as without it, for five shapes | the store's media model lies under the file, with its torn writes, hangs and refusals |
| Old or new at a cut before each write and each sync, from 0, 1 and 2 used slots, and the next save works | a model of the disk: each sector of 512 bytes that no sync has covered is old or new, alone, in rows and by chance |
| The same when the program is killed there, started again and then cut in its next save; and after a failed sync | the model keeps Linux's memory and the disk apart |
| The loop's ticks come each 10 ms and no pass reaches 20 ms while the disk holds a write or a sync for 3 and 29 s; the save counts only behind it. 40 s: given up, named, and the next change is saved | the layer's own loop, the store and this port, on the model's time |
| Each case of the table above | the model, and this PC's file system |
| Faults planted in the package are caught, each by the case that names it | |

The tests of read errors are the store's: this port has none, since it reads memory.
There the test adds the model's error. The port for the SPI flash and the codec alone
do not use this port and are not run again.

Once by hand, in a virtual machine: on ext4 a start reads the disk even when Linux's
memory holds something else. On other file systems that was not tried.

Not shown:

- Anything on a board or a card: how long a sync takes there, a real power cut, the
  loop's pause beside it.
- A card that damages blocks which it was not writing. No test on a PC shows that.
- A file system that does not write in place, such as btrfs: there a full disk can
  stop a later save, too.
