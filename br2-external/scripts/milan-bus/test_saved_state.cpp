// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
//
// test_saved_state.cpp: the port's calls one by one, its thread, and a disk that
// refuses a save.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <pthread.h>
#include <signal.h>

#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "store_bench.h"

using disk::Call;
using disk::Op;

namespace {

struct Asked {
    int policy = -1, inherit = -1;
    std::size_t stack = 0;
} asked;

}  // namespace

extern "C" {
int __real_pthread_create(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*);
int __wrap_pthread_create(pthread_t* thread, const pthread_attr_t* as, void* (*run)(void*), void* with) {
    pthread_attr_getschedpolicy(as, &asked.policy);
    pthread_attr_getinheritsched(as, &asked.inherit);
    pthread_attr_getstacksize(as, &asked.stack);
    return __real_pthread_create(thread, as, run, with);
}
}

namespace {

constexpr std::uint32_t kSlotB = JOURNAL_ADDRESS + JOURNAL_BYTES / 2;
constexpr std::uint32_t kLastPage = (bench::kPages - 1) * bench::kPage;
constexpr std::uint32_t kLastBytes = CONTAINER_BYTES - kLastPage;

class PortTest : public testing::Test {
protected:
    void SetUp() override {
        disk::reset();
        testing::internal::CaptureStdout();
        ASSERT_EQ(bench::start(), "");
        EXPECT_EQ(testing::internal::GetCapturedStdout(), "saved state: there was no /disk/state, made a new, empty one\n");
        disk::clear_trace();
        for (unsigned i = 0; i < sizeof(page); ++i) page[i] = static_cast<std::uint8_t>(i + 1);
    }
    void TearDown() override {
        bench::stop();
        disk::hook = nullptr;
    }
    int program(std::uint32_t address, std::uint32_t bytes) { return bench::port().program(nullptr, address, page, bytes); }
    int erase(std::uint32_t address) { return bench::port().erase(nullptr, address); }
    int busy() { return bench::port().busy(nullptr); }
    // Every call, and the answer once the worker is done.
    int done() {
        bench::let_worker_run();
        return busy();
    }
    std::uint8_t page[512];
};

// What the worker must do soon. A fault can keep it from ever doing it.
bool comes(const std::function<bool()>& what) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!what()) {
        if (std::chrono::steady_clock::now() > end) return false;
        sched_yield();
    }
    return true;
}

// Holds the worker in a call of kind `op` until let_go, or its own end.
class Hold {
public:
    explicit Hold(Op op, int error = 0) {
        disk::hook = [this, op, error](const Call& call) {
            if (call.op != op) return 0;
            std::unique_lock<std::mutex> lock(mutex);
            bench::worker_held = true;
            gone.wait(lock, [this] { return free; });
            bench::worker_held = false;
            return error;
        };
    }
    ~Hold() {
        let_go();
        disk::hook = nullptr;
    }
    void let_go() {
        {
            const std::lock_guard<std::mutex> lock(mutex);
            free = true;
        }
        gone.notify_all();
        while (bench::port().busy(nullptr) == 1) sched_yield();
    }

private:
    std::mutex mutex;
    std::condition_variable gone;
    bool free = false;
};

TEST_F(PortTest, BusyUntilTheSyncHasEnded) {
    Hold sync(Op::Sync);
    ASSERT_EQ(program(kSlotB + kLastPage, kLastBytes), 0);
    ASSERT_TRUE(comes([] { return bench::worker_held.load(); })) << "the worker never made the call";
    EXPECT_EQ(busy(), 1);
    EXPECT_EQ(saved_state_counts().syncs, 0u);
    disk::advance_us(1234567);
    EXPECT_EQ(busy(), 1);
    sync.let_go();
    EXPECT_EQ(busy(), 0);
    EXPECT_EQ(saved_state_counts().syncs, 1u);
    EXPECT_EQ(saved_state_counts().longest_sync_us, 1234567u);
}

TEST_F(PortTest, OneSyncBehindTheLastPageOfASlot) {
    for (const std::uint32_t slot : {JOURNAL_ADDRESS + 0u, kSlotB}) {
        disk::clear_trace();
        ASSERT_EQ(erase(slot), 0);
        ASSERT_EQ(done(), 0);
        for (std::uint32_t at = 0; at < CONTAINER_BYTES; at += bench::kPage) {
            ASSERT_EQ(program(slot + at, std::min<std::uint32_t>(bench::kPage, CONTAINER_BYTES - at)), 0);
            ASSERT_EQ(done(), 0);
        }
        const std::vector<Call> calls = disk::trace();
        ASSERT_EQ(calls.size(), bench::kCallsOfASave);
        for (unsigned i = 0; i < calls.size(); ++i) EXPECT_EQ(calls[i].op, i <= bench::kPages ? Op::Write : i == bench::kPages + 1 ? Op::Sync : Op::Read) << i;
    }
}

// Not in the file, nor in memory, which the running job still reads.
TEST_F(PortTest, NothingIsTakenWhileAJobRuns) {
    Hold write(Op::Write);
    ASSERT_EQ(program(kSlotB, 256), 0);
    ASSERT_TRUE(comes([] { return bench::worker_held.load(); })) << "the worker never made the call";
    const std::vector<std::uint8_t> first(page, page + 256);
    for (std::uint8_t& byte : page) byte ^= 0x55;
    EXPECT_NE(program(kSlotB, 256), 0);
    EXPECT_NE(erase(kSlotB), 0);
    write.let_go();
    EXPECT_EQ(busy(), 0);
    std::vector<unsigned long> places;
    for (const Call& call : disk::trace()) places.push_back(call.at);
    EXPECT_THAT(places, testing::ElementsAre(bench::kHead + JOURNAL_BYTES / 2));
    std::vector<std::uint8_t> read(256);
    ASSERT_EQ(bench::port().read(nullptr, kSlotB, read.data(), 256), 0);
    EXPECT_EQ(read, first);
    const disk::Bytes file = disk::in_memory(bench::kName);
    const auto at = file.begin() + bench::kHead + JOURNAL_BYTES / 2;
    EXPECT_EQ(std::vector<std::uint8_t>(at, at + 256), first);
}

// One page among good ones: the store learns it at that page, not at the sync.
TEST_F(PortTest, OneFailedWriteIsToldAtItsPage) {
    for (const std::uint32_t at : {0u, 256u, 512u}) {
        disk::hook = [at](const Call& call) { return call.op == Op::Write && at == 256u ? EIO : 0; };
        ASSERT_EQ(program(kSlotB + at, 256), 0);
        EXPECT_EQ(done(), at == 256u ? -1 : 0) << at;
    }
    EXPECT_EQ(saved_state_counts().failures, 1u);
}

// Of a container of four pages of the file, the disk spoils one sector and reports success.
TEST_F(PortTest, TheDiskIsAskedForEachPageOfTheContainer) {
    constexpr std::uint32_t kLarge = 14240, kLast = kLarge - kLarge % 256;
    const struct saved_state_layout large = {JOURNAL_ADDRESS, JOURNAL_BYTES, JOURNAL_BYTES / 2, kLarge, 256, 65536};
    bench::stop();
    for (const std::size_t spoiled : {0, 8, 16, 27}) {
        const struct nvm_flash* port;
        ASSERT_EQ(saved_state_open(bench::kName.c_str(), &large, &port), nullptr);
        const std::size_t sector = (bench::kHead + JOURNAL_BYTES / 2) / disk::kSector + spoiled;
        disk::spoil = [sector](std::size_t taken, disk::Bytes& content) {
            if (taken == sector) content[100] ^= 1;
        };
        EXPECT_EQ(port->erase(nullptr, kSlotB), 0);
        while (port->busy(nullptr) == 1) sched_yield();
        EXPECT_EQ(port->program(nullptr, kSlotB + kLast, page, kLarge - kLast), 0);
        while (port->busy(nullptr) == 1) sched_yield();
        EXPECT_EQ(port->busy(nullptr), -1) << "sector " << spoiled;
        EXPECT_EQ(saved_state_counts().syncs, 0u);
        disk::spoil = nullptr;
        saved_state_close();
    }
}

TEST_F(PortTest, RefusesWhatIsNotAPageOrNotInTheJournal) {
    const std::uint32_t end = JOURNAL_ADDRESS + JOURNAL_BYTES;
    EXPECT_NE(program(JOURNAL_ADDRESS, 0), 0);
    EXPECT_NE(program(JOURNAL_ADDRESS, 257), 0);
    EXPECT_NE(program(JOURNAL_ADDRESS + 255, 2), 0);
    EXPECT_NE(program(JOURNAL_ADDRESS - 1, 1), 0);
    EXPECT_NE(program(end, 1), 0);
    EXPECT_NE(erase(JOURNAL_ADDRESS - 1), 0);
    EXPECT_NE(erase(end), 0);
    EXPECT_NE(erase(0xffffffffu), 0);
    std::uint8_t to[8];
    EXPECT_NE(bench::port().read(nullptr, JOURNAL_ADDRESS - 1, to, 2), 0);
    EXPECT_NE(bench::port().read(nullptr, end - 1, to, 2), 0);
    EXPECT_NE(bench::port().read(nullptr, 0xffffffffu, to, 2), 0);
    EXPECT_NE(bench::port().read(nullptr, JOURNAL_ADDRESS, to, 0xffffffffu), 0);
    EXPECT_TRUE(disk::trace().empty());
    EXPECT_EQ(program(end - 1, 1), 0);
    EXPECT_EQ(done(), 0);
    EXPECT_EQ(erase(end - 1), 0);
    EXPECT_EQ(done(), 0);
}

TEST_F(PortTest, WhatIsWrittenIsReadAndLiesInTheFile) {
    ASSERT_EQ(erase(kSlotB + 65535), 0);
    ASSERT_EQ(done(), 0);
    ASSERT_EQ(program(kSlotB + 512 + 16, 240), 0);
    ASSERT_EQ(done(), 0);
    std::uint8_t to[258];
    ASSERT_EQ(bench::port().read(nullptr, kSlotB + 527, to, 242), 0);
    EXPECT_EQ(to[0], 0xff);
    EXPECT_EQ(std::vector<std::uint8_t>(to + 1, to + 241), std::vector<std::uint8_t>(page, page + 240));
    EXPECT_EQ(to[241], 0xff);
    const disk::Bytes file = disk::in_memory(bench::kName);
    const auto at = file.begin() + bench::kHead + JOURNAL_BYTES / 2 + 527;
    EXPECT_EQ(std::vector<std::uint8_t>(at, at + 242), std::vector<std::uint8_t>(to, to + 242));
}

TEST_F(PortTest, AnErrorStaysUntilTheNextJob) {
    disk::hook = [](const Call& call) { return call.op == Op::Sync ? EIO : 0; };
    ASSERT_EQ(program(kSlotB + kLastPage, kLastBytes), 0);
    EXPECT_LT(done(), 0);
    EXPECT_LT(busy(), 0);
    EXPECT_EQ(saved_state_counts().failures, 1u);
    disk::hook = nullptr;
    ASSERT_EQ(erase(kSlotB), 0);
    EXPECT_EQ(done(), 0);
}

TEST_F(PortTest, TimeOnlyGoesOn) {
    std::uint64_t last = bench::port().now_us(nullptr);
    EXPECT_EQ(last, disk::now_us());
    for (int i = 0; i < 3; ++i) {
        disk::advance_us(7);
        EXPECT_EQ(bench::port().now_us(nullptr), last + 7);
        last += 7;
    }
}

TEST_F(PortTest, TheThreadHasNoPriorityAndTakesNoSignal) {
    EXPECT_EQ(asked.policy, SCHED_OTHER);
    EXPECT_EQ(asked.inherit, PTHREAD_EXPLICIT_SCHED);
    EXPECT_EQ(asked.stack, 65536u);
    std::string open_signals;
    disk::hook = [&open_signals](const Call&) {
        sigset_t blocked;
        pthread_sigmask(SIG_SETMASK, nullptr, &blocked);
        for (const int number : {SIGHUP, SIGINT, SIGTERM, SIGTSTP, SIGALRM, SIGRTMIN, SIGRTMAX})
            if (!sigismember(&blocked, number)) open_signals += " " + std::to_string(number);
        return 0;
    };
    ASSERT_EQ(erase(kSlotB), 0);
    ASSERT_EQ(done(), 0);
    EXPECT_EQ(open_signals, "");
    sigset_t here;
    pthread_sigmask(SIG_SETMASK, nullptr, &here);
    EXPECT_FALSE(sigismember(&here, SIGTERM)) << "the loop's own thread must still take it";
}

// The end of the program does not leave a write half done.
TEST_F(PortTest, CloseWaitsForTheJob) {
    static std::atomic<bool> in_sync;
    in_sync = false;
    disk::hook = [](const Call& call) {
        if (call.op != Op::Sync) return 0;
        in_sync = true;
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        return 0;
    };
    ASSERT_EQ(program(kSlotB + kLastPage, kLastBytes), 0);
    ASSERT_TRUE(comes([] { return in_sync.load(); })) << "the worker never synced";
    bench::stop();
    EXPECT_TRUE(disk::dirty(bench::kName).empty());
}

// A build whose two sides agree gives the numbers of milan-fpga's Python.
TEST_F(PortTest, TheLayoutIsTheStores) {
    saved_state_layout layout{};
    ASSERT_EQ(store_layout(&layout), nullptr);
    EXPECT_EQ(layout.journal, JOURNAL_ADDRESS + 0u);
    EXPECT_EQ(layout.journal_bytes, JOURNAL_BYTES + 0u);
    EXPECT_EQ(layout.slot_bytes, JOURNAL_BYTES / 2u);
    EXPECT_EQ(layout.container_bytes, CONTAINER_BYTES + 0u);
    EXPECT_EQ(layout.page_bytes, 256u);
    EXPECT_EQ(layout.block_bytes, 65536u);
}

struct Trouble {
    const char* name;
    Op op;
    int error;
    const char* text;
};

class TroubleTest : public testing::TestWithParam<Trouble> {
protected:
    void TearDown() override { bench::stop(); }
};

// The disk refuses for good: three tries, one line, the old state stays, and the next change is saved once it is well again.
TEST_P(TroubleTest, IsNamedAndCostsOnlyTheNewSave) {
    disk::reset();
    ASSERT_EQ(bench::start(), "");
    ASSERT_TRUE(bench::save(1));
    const bench::State old = bench::state();
    disk::hook = [](const Call& call) { return call.op == GetParam().op ? GetParam().error : 0; };
    testing::internal::CaptureStdout();
    EXPECT_FALSE(bench::save(2));
    // Where only the look at the disk fails, the disk has the new save
    const bench::State kept = GetParam().op == Op::Read ? bench::state() : old;
    EXPECT_EQ(nvm_store_status()->commits_failed, 3u);
    EXPECT_EQ(nvm_store_status()->abandoned, 1u);
    bench::stop();
    EXPECT_EQ(testing::internal::GetCapturedStdout(),
              std::string("saved state: /disk/state ") + GetParam().text + "\n");
    disk::hook = nullptr;
    disk::power_cut([](std::size_t, std::size_t) { return std::size_t{0}; });
    ASSERT_EQ(bench::start(), "");
    EXPECT_EQ(bench::state(), kept);
    EXPECT_TRUE(bench::save(3));
    const bench::State now = bench::state();
    bench::stop();
    disk::power_cut([](std::size_t, std::size_t) { return std::size_t{0}; });
    ASSERT_EQ(bench::start(), "");
    EXPECT_EQ(bench::state(), now);
    bench::stop();
}

INSTANTIATE_TEST_SUITE_P(Rows, TroubleTest,
                         testing::Values(Trouble{"Full", Op::Write, ENOSPC, "cannot be written: No space left on device"},
                                         Trouble{"ReadOnly", Op::Write, EROFS, "cannot be written: Read-only file system"},
                                         Trouble{"Broken", Op::Sync, EIO, "cannot be written: Input/output error"},
                                         Trouble{"Unreadable", Op::Read, EIO, "cannot be read after its sync: Input/output error"}),
                         [](const auto& row) { return std::string(row.param.name); });

class LyingDiskTest : public testing::Test {
protected:
    void TearDown() override { bench::stop(); }
};

// The disk writes something else and reports success. The old save must live, and the log must name it.
TEST_F(LyingDiskTest, ADiskThatLiesCostsOnlyTheNewSave) {
    disk::reset();
    ASSERT_EQ(bench::start(), "");
    ASSERT_TRUE(bench::save(1));
    const bench::State old = bench::state();
    disk::spoil = [](std::size_t, disk::Bytes& content) { content[17] ^= 0x10; };
    testing::internal::CaptureStdout();
    EXPECT_FALSE(bench::save(2));
    EXPECT_EQ(nvm_store_status()->commits_ok, 1u);
    EXPECT_EQ(nvm_store_status()->commits_failed, 3u);
    EXPECT_FALSE(bench::save(3)) << "the slot with the good save must not be taken next";
    bench::stop();
    EXPECT_EQ(testing::internal::GetCapturedStdout(),
              "saved state: /disk/state cannot be written: the disk reports success and holds other bytes\n");
    disk::spoil = nullptr;
    disk::power_cut([](std::size_t, std::size_t) { return std::size_t{0}; });
    ASSERT_EQ(bench::start(), "");
    EXPECT_EQ(bench::state(), old);
    EXPECT_TRUE(bench::save(4));
}

}  // namespace
