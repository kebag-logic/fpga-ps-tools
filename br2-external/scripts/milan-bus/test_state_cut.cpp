// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
//
// test_state_cut.cpp: old or new, never a mix (CHI-L04, NFR-REL-03): the program
// or the power ends before each write and each sync of a save, and what no sync
// had covered reaches the disk in any part.

#include <gtest/gtest.h>

#include <cerrno>
#include <random>

#include "store_bench.h"

using bench::State;
using disk::Call;
using disk::Op;

namespace {

constexpr unsigned kFirst = 1, kSecond = 2, kNew = 3, kNext = 4;

// What may have reached the disk of n sectors: none, all, each alone, all but
// one, each prefix, and `random` draws that also take earlier writes of a sector.
std::vector<disk::Choice> choices(const std::vector<disk::Dirty>& dirty, bool each, unsigned random) {
    std::vector<disk::Choice> out;
    out.push_back([](std::size_t, std::size_t) { return std::size_t{0}; });
    out.push_back([](std::size_t, std::size_t versions) { return versions; });
    for (std::size_t i = 0; each && i < dirty.size(); ++i) {
        const std::size_t one = dirty[i].sector;
        out.push_back([one](std::size_t sector, std::size_t versions) { return sector == one ? versions : 0; });
        out.push_back([one](std::size_t sector, std::size_t versions) { return sector == one ? 0 : versions; });
        out.push_back([one](std::size_t sector, std::size_t versions) { return sector <= one ? versions : 0; });
    }
    for (unsigned i = 0; !dirty.empty() && i < random; ++i) {
        auto draw = std::make_shared<std::mt19937>(i + 1);
        out.push_back([draw](std::size_t, std::size_t versions) { return (*draw)() % (versions + 1); });
    }
    return out;
}

// A disk with the saves of `slots` slots, and what the store then starts with.
struct Base {
    std::shared_ptr<disk::Snapshot> moment;
    State old;
};
Base base(int slots) {
    disk::reset();
    EXPECT_EQ(bench::start(), "");
    for (int i = 0; i < slots; ++i) EXPECT_TRUE(bench::save(i == 0 ? kFirst : kSecond));
    bench::stop();
    EXPECT_EQ(bench::start(), "");
    Base out{nullptr, bench::state()};
    EXPECT_EQ(nvm_store_status()->auth, slots - 1);
    bench::stop();
    out.moment = disk::snapshot();
    return out;
}

// What a start must find once change(seed) is saved on top of `before`.
State restored(State before, unsigned seed) {
    for (nvm_rec r = nvm_rec_first(); r.ok; r = nvm_rec_next(r)) {
        if (r.index != 0) continue;
        auto& [valid, value] = before[r.id];
        valid = 1;
        for (unsigned j = 0; j < r.plen; ++j) value[j] = static_cast<std::uint8_t>(r.id * 131u + j * 17u + seed * 29u);
    }
    return before;
}

class CutTest : public testing::TestWithParam<int> {
protected:
    void TearDown() override {
        disk::hook = nullptr;
        bench::stop();
    }
};

TEST_P(CutTest, OldOrNewAtEachWriteAndSync) {
    const Base from = base(GetParam());
    const State fresh = restored(from.old, kNew);
    ASSERT_TRUE(from.old != fresh);
    unsigned cuts = 0, old_ones = 0, new_ones = 0;
    for (unsigned k = 1; k <= bench::kCallsOfASave + 1; ++k) {
        disk::restore(from.moment);
        ASSERT_EQ(bench::start(), "");
        bench::die_before(k);
        ASSERT_EQ(bench::save(kNew), k > bench::kCallsOfASave) << "before call " << k;
        bench::stop();
        disk::hook = nullptr;
        disk::restart();
        const auto moment = disk::snapshot();
        unsigned n = 0;
        for (const disk::Choice& choice : choices(disk::dirty(bench::kName), true, 200)) {
            disk::restore(moment);
            disk::power_cut(choice);
            ASSERT_EQ(bench::start(), "");
            const State now = bench::state();
            const bool is_new = now == fresh;
            ASSERT_TRUE(is_new || (now == from.old && k <= bench::kCallsOfASave))
                << "neither old nor new, or a save is lost: before call " << k << ", choice " << n;
            ++cuts, ++(is_new ? new_ones : old_ones);
            if (n++ % 16 < 2) {
                ASSERT_TRUE(bench::save(kNext)) << "no save after the cut before call " << k << ", choice " << n - 1;
                bench::stop();
                disk::power_cut([](std::size_t, std::size_t) { return std::size_t{0}; });
                ASSERT_EQ(bench::start(), "");
                ASSERT_TRUE(bench::state() == restored(now, kNext));
            }
            bench::stop();
        }
    }
    EXPECT_GT(old_ones, 0u);
    EXPECT_GT(new_ones, 1u) << "no cut before the sync's end left a whole container";
    RecordProperty("cuts", static_cast<int>(cuts));
}

// A kill ends a write of 64 KiB at any page of memory: the erase of a slot is half done.
TEST_P(CutTest, OldOrNewAfterAKillInsideAWrite) {
    const Base from = base(GetParam());
    for (const unsigned k : {1u, 2u, bench::kPages + 1}) {
        for (const std::size_t bytes : {std::size_t{100}, std::size_t{4096}, std::size_t{32768}, std::size_t{61440}}) {
            if (k != 1 && bytes != 100) continue;
            disk::restore(from.moment);
            ASSERT_EQ(bench::start(), "");
            bench::die_inside(k, bytes);
            ASSERT_FALSE(bench::save(kNew));
            bench::stop();
            disk::hook = nullptr;
            disk::restart();
            ASSERT_EQ(disk::dirty(bench::kName).empty(), false);
            const auto killed = disk::snapshot();
            ASSERT_EQ(bench::start(), "");
            ASSERT_TRUE(bench::state() == from.old) << "started again after " << bytes << " bytes of write " << k;
            ASSERT_TRUE(bench::save(kNext));
            bench::stop();
            disk::restore(killed);
            for (const disk::Choice& choice : choices(disk::dirty(bench::kName), false, 20)) {
                disk::restore(killed);
                disk::power_cut(choice);
                ASSERT_EQ(bench::start(), "");
                ASSERT_TRUE(bench::state() == from.old) << "a cut after " << bytes << " bytes of write " << k;
                ASSERT_TRUE(bench::save(kNext));
                bench::stop();
            }
        }
    }
}

// One write among good ones fails, once: the save is made again from the erase on.
TEST_P(CutTest, AfterOneFailedWriteTheWholeContainerIsWrittenAgain) {
    const Base from = base(GetParam());
    for (unsigned k = 1; k <= bench::kPages + 1; ++k) {
        disk::restore(from.moment);
        ASSERT_EQ(bench::start(), "");
        unsigned writes = 0;
        disk::hook = [&writes, k](const Call& call) { return call.op == Op::Write && ++writes == k ? EIO : 0; };
        bench::change(kNew);
        bench::run();
        EXPECT_EQ(nvm_store_status()->commits_failed, 1u) << "write " << k;
        EXPECT_EQ(nvm_store_status()->commits_ok, 1u) << "write " << k;
        EXPECT_EQ(writes, k + 1 + bench::kPages) << "write " << k;
        disk::hook = nullptr;
        bench::stop();
        disk::power_cut([](std::size_t, std::size_t) { return std::size_t{0}; });
        ASSERT_EQ(bench::start(), "");
        EXPECT_TRUE(bench::state() == restored(from.old, kNew)) << "write " << k;
        bench::stop();
    }
}

// The program dies, Linux does not: the next start finds in memory what may not be on the disk.
TEST_P(CutTest, AKillThenACutInTheNextSave) {
    const Base from = base(GetParam());
    const State fresh = restored(from.old, kNew);
    unsigned whole_without_sync = 0;
    for (unsigned k = 1; k <= bench::kCallsOfASave + 1; ++k) {
        disk::restore(from.moment);
        ASSERT_EQ(bench::start(), "");
        bench::die_before(k);
        bench::save(kNew);
        bench::stop();
        disk::hook = nullptr;
        disk::restart();
        const auto killed = disk::snapshot();
        for (unsigned j = 1; j <= bench::kCallsOfASave + 1; ++j) {
            disk::restore(killed);
            ASSERT_EQ(bench::start(), "");
            const State begun = bench::state();
            ASSERT_TRUE(begun == fresh || (begun == from.old && k <= bench::kCallsOfASave));
            whole_without_sync += begun == fresh && k <= bench::kCallsOfASave;
            bench::die_before(j);
            ASSERT_EQ(bench::save(kNext), j > bench::kCallsOfASave);
            bench::stop();
            disk::hook = nullptr;
            disk::restart();
            const auto moment = disk::snapshot();
            for (const disk::Choice& choice : choices(disk::dirty(bench::kName), false, 12)) {
                disk::restore(moment);
                disk::power_cut(choice);
                ASSERT_EQ(bench::start(), "");
                const State now = bench::state();
                bench::stop();
                ASSERT_TRUE(now == restored(begun, kNext) || (now == begun && j <= bench::kCallsOfASave))
                    << "killed before call " << k << ", cut before call " << j << " of the next save";
            }
        }
    }
    EXPECT_GT(whole_without_sync, 0u) << "the case of the whole container without its sync was not met";
}

// Linux keeps the pages of a failed sync and calls them clean, those that it has
// written and those that it has not. The start must not believe them.
TEST_P(CutTest, AStartAfterAFailedSyncReadsTheDisk) {
    const Base from = base(GetParam());
    const disk::Choice written[] = {
        [](std::size_t, std::size_t) { return std::size_t{0}; },
        [](std::size_t sector, std::size_t versions) { return sector % 2 ? versions : 0; },
        [](std::size_t sector, std::size_t versions) { return sector % 2 ? 0 : versions; },
        // All but the container's first sector, with its head, and its last one
        [](std::size_t sector, std::size_t versions) { return sector % 128 == 8 ? 0 : versions; },
        [](std::size_t sector, std::size_t versions) { return sector % 128 == 8 + (CONTAINER_BYTES - 1) / 512 ? 0 : versions; },
    };
    for (const disk::Choice& part : written) {
        disk::restore(from.moment);
        ASSERT_EQ(bench::start(), "");
        disk::failed_sync = part;
        disk::hook = [](const Call& call) { return call.op == Op::Sync ? EIO : 0; };
        bench::change(kNew);
        bench::run([] { return nvm_store_status()->commits_failed == 1; });
        ASSERT_EQ(nvm_store_status()->commits_failed, 1u);
        disk::kill();
        bench::stop();
        disk::hook = nullptr;
        disk::restart();
        ASSERT_TRUE(disk::in_memory(bench::kName) != disk::on_disk(bench::kName));
        ASSERT_TRUE(disk::dirty(bench::kName).empty());
        const auto moment = disk::snapshot();
        for (unsigned j = 1; j <= bench::kCallsOfASave + 1; ++j) {
            disk::restore(moment);
            ASSERT_EQ(bench::start(), "");
            ASSERT_TRUE(bench::state() == from.old) << "the start took what only memory holds";
            bench::die_before(j);
            bench::save(kNext);
            bench::stop();
            disk::hook = nullptr;
            disk::restart();
            const auto cut = disk::snapshot();
            for (const disk::Choice& choice : choices(disk::dirty(bench::kName), false, 12)) {
                disk::restore(cut);
                disk::power_cut(choice);
                ASSERT_EQ(bench::start(), "");
                const State now = bench::state();
                bench::stop();
                ASSERT_TRUE(now == restored(from.old, kNext) || (now == from.old && j <= bench::kCallsOfASave))
                    << "cut before call " << j << " of the next save";
            }
        }
    }
}

// The sync's error does not say which page it was: all of the slot is written again.
TEST_P(CutTest, AfterAFailedSyncTheWholeContainerIsWrittenAgain) {
    const Base from = base(GetParam());
    disk::restore(from.moment);
    ASSERT_EQ(bench::start(), "");
    unsigned syncs = 0;
    disk::hook = [&syncs](const Call& call) { return call.op == Op::Sync && ++syncs == 1 ? EIO : 0; };
    disk::clear_trace();
    bench::change(kNew);
    bench::run();
    EXPECT_EQ(nvm_store_status()->commits_failed, 1u);
    EXPECT_EQ(nvm_store_status()->commits_ok, 1u);
    bench::stop();
    disk::hook = nullptr;

    std::vector<Call> calls;
    for (const Call& call : disk::trace())
        if (call.op == Op::Write || call.op == Op::Sync) calls.push_back(call);
    constexpr unsigned kOnce = 1 + bench::kPages + 1;
    ASSERT_EQ(calls.size(), 2 * kOnce);
    const std::uint64_t slot = bench::kHead + (GetParam() == 1 ? JOURNAL_BYTES / 2 : 0);
    for (unsigned i = 0; i < calls.size(); ++i) {
        const unsigned n = i % kOnce;
        ASSERT_EQ(calls[i].op, n + 1 == kOnce ? Op::Sync : Op::Write) << i;
        if (calls[i].op == Op::Sync) continue;
        EXPECT_EQ(calls[i].at, slot + (n == 0 ? 0 : (n - 1) * bench::kPage)) << i;
        EXPECT_EQ(calls[i].bytes, n == 0                ? bench::kBlock
                                  : n == bench::kPages ? CONTAINER_BYTES - (bench::kPages - 1) * bench::kPage
                                                        : bench::kPage) << i;
    }
    EXPECT_GE(calls[kOnce].us - calls[kOnce - 1].us, 1000000u) << "the store waits 1 s";
    disk::power_cut([](std::size_t, std::size_t) { return std::size_t{0}; });
    ASSERT_EQ(bench::start(), "");
    EXPECT_TRUE(bench::state() == restored(from.old, kNew));
    bench::stop();
}

INSTANTIATE_TEST_SUITE_P(Slots, CutTest, testing::Values(0, 1, 2), testing::PrintToStringParamName());

}  // namespace
