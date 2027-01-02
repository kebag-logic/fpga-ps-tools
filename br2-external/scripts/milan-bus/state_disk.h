// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
//
// state_disk.h: a disk and Linux's memory in front of it, under the system calls
// of state_file.c (linked with WRAPPED). It has the files below "/disk/"; all
// others are the real ones.
//
// What a write leaves in memory reaches the disk in sectors of 512 bytes, in any
// order or not at all, until a sync has ended. A failed sync brings some sectors
// to the disk and others not, and Linux takes its memory for clean all the same:
// the disk then lacks what memory shows, and no later sync says so. A read with
// O_DIRECT gives what is on its way to the disk, and where memory is clean, the
// disk; on some file systems it gives memory. Names reach the disk with the sync
// of their folder.

#ifndef STATE_DISK_H
#define STATE_DISK_H

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace disk {

constexpr std::size_t kSector = 512;
using Bytes = std::vector<std::uint8_t>;

enum class Op { Open, Stat, Read, Write, Sync, Rename, Unlink };

struct Call {
    Op op;
    std::string name;       // the path as it was opened
    std::uint64_t at = 0;   // Read and Write: place in the file
    std::size_t bytes = 0;
    std::uint64_t us = 0;   // the model's time when it began
    bool direct = false;    // with O_DIRECT
};

// A new, empty disk with the folder "/disk", no hook, time 0, an empty trace.
void reset();

// Called before each call of the program, in the thread that makes it, and may
// hold it up. 0: the call goes on; else the call fails with this errno and does
// nothing, but for a sync that fails: see failed_sync.
extern std::function<int(const Call&)> hook;
extern std::size_t write_most;  // a write takes at most so many bytes; 0: all
std::vector<Call> trace();      // every call since reset or clear_trace
void clear_trace();

// From now on every call fails and does nothing: the program is dead.
void kill();
// From a hook, of the write that it is asked about: its first `bytes` reach
// Linux's memory, then the program is dead.
void kill_inside(std::size_t bytes);
// The program can be started again. Linux's memory is as the dead one left it.
void restart();

// What one sector holds after a power cut: 0 what the disk had, n the n-th write
// since then; `versions` is the number of those writes, 1 or more.
using Choice = std::function<std::size_t(std::size_t sector, std::size_t versions)>;
struct Dirty { std::size_t sector, versions; };
// What a failed sync leaves of a sector on the disk. After reset: every second
// sector has the new content, the others the old one.
extern Choice failed_sync;
// What the disk makes of a sector that it takes, with success. After reset: nullptr.
extern std::function<void(std::size_t sector, Bytes& content)> spoil;
// What a read with O_DIRECT gives, and what Linux says about it to statx.
enum class Direct { Disk, MemoryAndSaysSo, MemoryAndSaysNothing };
extern Direct direct;
// The sectors of a file that a cut may leave old or new.
std::vector<Dirty> dirty(const std::string& name);
// The power fails and comes back: memory is gone. `names_too`: new names that no
// sync of the folder has covered are on the disk.
void power_cut(const Choice& choice, bool names_too = true);

// The state of the whole, to try several cuts from one moment.
struct Snapshot;
std::shared_ptr<Snapshot> snapshot();
void restore(const std::shared_ptr<Snapshot>& moment);

// A file as it lies there, in memory and on the disk alike.
void put(const std::string& name, const Bytes& content);
bool exists(const std::string& name);
Bytes in_memory(const std::string& name);
Bytes on_disk(const std::string& name);

// Time: CLOCK_MONOTONIC as the package sees it. CLOCK_REALTIME is set back by an
// hour with each look at it.
void advance_us(std::uint64_t us);
std::uint64_t now_us();

}  // namespace disk

#endif
