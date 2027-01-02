// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// state_disk.cpp: see state_disk.h.

#include "state_disk.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdarg>
#include <cstring>
#include <ctime>
#include <map>
#include <mutex>

namespace disk {

namespace {

using File = std::size_t;  // index in World::files
constexpr File kFolder = SIZE_MAX;

struct Content {
    Bytes memory, disk;
    std::map<std::size_t, std::vector<Bytes>> versions;  // by sector, what was written since the last sync

    void grow(std::size_t size) {
        if (memory.size() < size) memory.resize(size, 0);
        if (disk.size() < size) disk.resize(size, 0);  // a size without its bytes reads as 0
    }
};

struct World {
    std::vector<Content> files;
    std::map<std::string, File> names, names_on_disk;
};

struct Handle {
    std::string name;
    File file = kFolder;
    int flags = 0;
};

constexpr int kFirstHandle = 100000;
std::recursive_mutex lock;
World world;
std::map<int, Handle> handles;
std::vector<Call> calls;
std::atomic<bool> dead;
std::atomic<std::uint64_t> time_us;
std::atomic<std::uint64_t> set_back;
std::atomic<std::size_t> last_bytes;  // of a dying program

bool ours(const char* path) { return std::strncmp(path, "/disk", 5) == 0 && (path[5] == '/' || path[5] == 0); }

// What the hook says to a call, or EIO from a dead program.
int ask(Call call) {
    call.us = time_us;
    if (dead) return EIO;
    {
        const std::lock_guard<std::recursive_mutex> hold(lock);
        calls.push_back(call);
    }
    const int error = hook ? hook(call) : 0;
    return dead ? EIO : error;
}

int fail(int error) {
    errno = error;
    return -1;
}

// Only what Linux takes for dirty: what an earlier sync has lost stays lost.
void to_disk(Content& file, const Choice& choice) {
    for (const auto& [sector, versions] : file.versions) {
        const std::size_t version = choice(sector, versions.size());
        if (version == 0) continue;
        Bytes content = versions.at(version - 1);
        if (spoil) spoil(sector, content);
        std::memcpy(file.disk.data() + sector * kSector, content.data(), kSector);
    }
    file.versions.clear();
}

}  // namespace

struct Snapshot { World world; };

std::function<int(const Call&)> hook;
std::size_t write_most;
Choice failed_sync;
std::function<void(std::size_t, Bytes&)> spoil;
Direct direct;

void reset() {
    const std::lock_guard<std::recursive_mutex> hold(lock);
    world = {};
    handles.clear();
    calls.clear();
    hook = nullptr;
    write_most = 0;
    failed_sync = [](std::size_t sector, std::size_t versions) { return sector % 2 ? versions : 0; };
    spoil = nullptr;
    direct = Direct::Disk;
    last_bytes = 0;
    dead = false;
    time_us = 0;
    set_back = 0;
}

std::vector<Call> trace() {
    const std::lock_guard<std::recursive_mutex> hold(lock);
    return calls;
}
void clear_trace() {
    const std::lock_guard<std::recursive_mutex> hold(lock);
    calls.clear();
}

void kill() { dead = true; }
void kill_inside(std::size_t bytes) { last_bytes = bytes; }
void restart() {
    const std::lock_guard<std::recursive_mutex> hold(lock);
    handles.clear();
    dead = false;
}

std::vector<Dirty> dirty(const std::string& name) {
    const std::lock_guard<std::recursive_mutex> hold(lock);
    std::vector<Dirty> out;
    for (const auto& [sector, versions] : world.files.at(world.names.at(name)).versions)
        out.push_back({sector, versions.size()});
    return out;
}

void power_cut(const Choice& choice, bool names_too) {
    const std::lock_guard<std::recursive_mutex> hold(lock);
    for (Content& file : world.files) {
        to_disk(file, choice);
        file.memory = file.disk;
    }
    if (names_too) world.names_on_disk = world.names;
    world.names = world.names_on_disk;
    handles.clear();
    dead = false;
}

std::shared_ptr<Snapshot> snapshot() {
    const std::lock_guard<std::recursive_mutex> hold(lock);
    return std::make_shared<Snapshot>(Snapshot{world});
}
void restore(const std::shared_ptr<Snapshot>& moment) {
    const std::lock_guard<std::recursive_mutex> hold(lock);
    world = moment->world;
    handles.clear();
    dead = false;
}

void put(const std::string& name, const Bytes& content) {
    const std::lock_guard<std::recursive_mutex> hold(lock);
    world.files.push_back({content, content, {}});
    world.names[name] = world.names_on_disk[name] = world.files.size() - 1;
}
bool exists(const std::string& name) {
    const std::lock_guard<std::recursive_mutex> hold(lock);
    return world.names.count(name) != 0;
}
Bytes in_memory(const std::string& name) {
    const std::lock_guard<std::recursive_mutex> hold(lock);
    return world.files.at(world.names.at(name)).memory;
}
Bytes on_disk(const std::string& name) {
    const std::lock_guard<std::recursive_mutex> hold(lock);
    return world.files.at(world.names.at(name)).disk;
}

void advance_us(std::uint64_t us) { time_us += us; }
std::uint64_t now_us() { return time_us; }

namespace {

int open_here(const char* path, int flags) {
    if (const int error = ask({Op::Open, path, 0, 0, 0, (flags & O_DIRECT) != 0})) return fail(error);
    const std::lock_guard<std::recursive_mutex> hold(lock);
    const int number = kFirstHandle + static_cast<int>(calls.size());
    if (std::string(path) == "/disk") {
        handles[number] = {path, kFolder, flags};
        return number;
    }
    if (std::strrchr(path, '/') != path + 5) return fail(ENOENT);  // no folder but "/disk"
    if (!world.names.count(path)) {
        if (!(flags & O_CREAT)) return fail(ENOENT);
        world.files.emplace_back();
        world.names[path] = world.files.size() - 1;
    } else if (flags & O_TRUNC) {
        world.files[world.names[path]] = {};
    }
    handles[number] = {path, world.names[path], flags};
    return number;
}

ssize_t read_here(int number, void* to, std::size_t bytes, off_t at) {
    Handle handle;
    {
        const std::lock_guard<std::recursive_mutex> hold(lock);
        handle = handles.at(number);
    }
    const bool past_memory = (handle.flags & O_DIRECT) != 0;
    if (const int error = ask({Op::Read, handle.name, static_cast<std::uint64_t>(at), bytes, 0, past_memory})) return fail(error);
    if (past_memory && (reinterpret_cast<std::uintptr_t>(to) % 4096 || at % 4096 || bytes % 4096)) return fail(EINVAL);
    const std::lock_guard<std::recursive_mutex> hold(lock);
    const Content& file = world.files.at(handle.file);
    const std::size_t from = static_cast<std::size_t>(at);
    if (from >= file.memory.size()) return 0;
    bytes = std::min(bytes, file.memory.size() - from);
    auto* out = static_cast<std::uint8_t*>(to);
    const bool from_disk = past_memory && direct == Direct::Disk;
    std::memcpy(out, (from_disk ? file.disk : file.memory).data() + from, bytes);
    if (from_disk)  // in whole sectors
        for (auto it = file.versions.lower_bound(from / kSector); it != file.versions.end() && it->first * kSector < from + bytes; ++it)
            std::memcpy(out + (it->first * kSector - from), file.memory.data() + it->first * kSector, kSector);
    return static_cast<ssize_t>(bytes);
}

ssize_t write_here(int number, const void* from, std::size_t bytes, off_t at) {
    Handle handle;
    {
        const std::lock_guard<std::recursive_mutex> hold(lock);
        handle = handles.at(number);
    }
    if (const int error = ask({Op::Write, handle.name, static_cast<std::uint64_t>(at), bytes, 0, (handle.flags & O_DIRECT) != 0}))
        return fail(error);
    const std::lock_guard<std::recursive_mutex> hold(lock);
    Content& file = world.files.at(handle.file);
    if (write_most != 0) bytes = std::min(bytes, write_most);
    const std::size_t last = last_bytes.exchange(0);
    if (last != 0) bytes = std::min(bytes, last);
    const std::size_t to = static_cast<std::size_t>(at);
    file.grow((to + bytes + kSector - 1) / kSector * kSector);
    std::memcpy(file.memory.data() + to, from, bytes);
    for (std::size_t sector = to / kSector; sector * kSector < to + bytes; ++sector) {
        const auto begin = file.memory.begin() + static_cast<std::ptrdiff_t>(sector * kSector);
        file.versions[sector].emplace_back(begin, begin + kSector);
    }
    if (last != 0) {
        dead = true;
        return fail(EIO);
    }
    return static_cast<ssize_t>(bytes);
}

int sync_here(int number) {
    Handle handle;
    {
        const std::lock_guard<std::recursive_mutex> hold(lock);
        handle = handles.at(number);
    }
    const int error = ask({Op::Sync, handle.name});
    if (dead) return fail(EIO);
    const std::lock_guard<std::recursive_mutex> hold(lock);
    if (handle.file != kFolder) {
        to_disk(world.files.at(handle.file), error ? failed_sync : [](std::size_t, std::size_t versions) { return versions; });
    } else if (error == 0) {
        world.names_on_disk = world.names;
    }
    return error ? fail(error) : 0;
}

}  // namespace
}  // namespace disk

using disk::Op;
using disk::kFirstHandle;

extern "C" {

int __real_open(const char* path, int flags, ...);
int __wrap_open(const char* path, int flags, ...) {
    va_list list;
    va_start(list, flags);
    const mode_t mode = flags & O_CREAT ? va_arg(list, mode_t) : 0;
    va_end(list);
    return disk::ours(path) ? disk::open_here(path, flags) : __real_open(path, flags, mode);
}

int __real_close(int file);
int __wrap_close(int file) {
    if (file < kFirstHandle) return __real_close(file);
    const std::lock_guard<std::recursive_mutex> hold(disk::lock);
    disk::handles.erase(file);
    return 0;
}

int __real_fstat(int file, struct stat* is);
int __wrap_fstat(int file, struct stat* is) {
    if (file < kFirstHandle) return __real_fstat(file, is);
    const std::lock_guard<std::recursive_mutex> hold(disk::lock);
    const disk::Handle& handle = disk::handles.at(file);
    if (const int error = disk::ask({Op::Stat, handle.name})) return disk::fail(error);
    *is = {};
    is->st_mode = handle.file == disk::kFolder ? S_IFDIR : S_IFREG;
    if (handle.file != disk::kFolder) is->st_size = static_cast<off_t>(disk::world.files.at(handle.file).memory.size());
    return 0;
}

int __real_statx(int folder, const char* path, int flags, unsigned mask, struct statx* is);
int __wrap_statx(int file, const char* path, int flags, unsigned mask, struct statx* is) {
    if (file < kFirstHandle) return __real_statx(file, path, flags, mask, is);
    const std::lock_guard<std::recursive_mutex> hold(disk::lock);
    if (const int error = disk::ask({Op::Stat, disk::handles.at(file).name})) return disk::fail(error);
    *is = {};
    if (disk::direct != disk::Direct::MemoryAndSaysNothing) is->stx_mask = mask & STATX_DIOALIGN;
    if (disk::direct == disk::Direct::Disk) is->stx_dio_offset_align = is->stx_dio_mem_align = disk::kSector;
    return 0;
}

ssize_t __real_pread(int file, void* to, size_t bytes, off_t at);
ssize_t __wrap_pread(int file, void* to, size_t bytes, off_t at) {
    return file < kFirstHandle ? __real_pread(file, to, bytes, at) : disk::read_here(file, to, bytes, at);
}

ssize_t __real_pwrite(int file, const void* from, size_t bytes, off_t at);
ssize_t __wrap_pwrite(int file, const void* from, size_t bytes, off_t at) {
    return file < kFirstHandle ? __real_pwrite(file, from, bytes, at) : disk::write_here(file, from, bytes, at);
}

int __real_fsync(int file);
int __wrap_fsync(int file) { return file < kFirstHandle ? __real_fsync(file) : disk::sync_here(file); }
int __real_fdatasync(int file);
int __wrap_fdatasync(int file) { return file < kFirstHandle ? __real_fdatasync(file) : disk::sync_here(file); }

int __real_rename(const char* from, const char* to);
int __wrap_rename(const char* from, const char* to) {
    if (!disk::ours(from)) return __real_rename(from, to);
    if (const int error = disk::ask({Op::Rename, to})) return disk::fail(error);
    const std::lock_guard<std::recursive_mutex> hold(disk::lock);
    disk::world.names[to] = disk::world.names.at(from);
    disk::world.names.erase(from);
    return 0;
}

int __real_unlink(const char* path);
int __wrap_unlink(const char* path) {
    if (!disk::ours(path)) return __real_unlink(path);
    if (const int error = disk::ask({Op::Unlink, path})) return disk::fail(error);
    const std::lock_guard<std::recursive_mutex> hold(disk::lock);
    return disk::world.names.erase(path) ? 0 : disk::fail(ENOENT);
}

int __wrap_clock_gettime(clockid_t clock, struct timespec* now) {
    std::uint64_t us = disk::time_us;
    if (clock != CLOCK_MONOTONIC) us += 3600000000ull * (1000 - ++disk::set_back);
    *now = {static_cast<time_t>(us / 1000000), static_cast<long>(us % 1000000 * 1000)};
    return 0;
}

}  // extern "C"
