// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
//
// test_state_loop.cpp: the layer's own loop, the store as its step and our port,
// while the disk holds a write or a sync for seconds (CHI-L04, L06): the loop
// keeps its 20 ms, and the save counts only once the disk has it.
//
// Time is the fabric's model's. If the loop itself waited for the disk, nobody
// would move that time; then the worker moves it, and the pass shows the seconds.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <chrono>
#include <condition_variable>
#include <mutex>

#include "fabric_model.h"
#include "store_bench.h"

extern "C" {
#include "bus.h"
#include "ctrl_loop.h"
#include "fresh.h"
#include "mbx.h"
#include "mbx_hal.h"
}

using disk::Call;
using disk::Op;

namespace {

constexpr std::uint64_t kServiceStepUs = 20000;  // NFR-SCOUT-03
constexpr auto kLoopStands = std::chrono::seconds(5);

// One call of the worker that the disk holds for some time.
struct Held {
    std::mutex mutex;
    std::condition_variable gone;
    std::uint64_t until_us = 0;  // 0: nothing is held
    std::uint64_t began_us = 0;
    bool over = false;

    int wait(std::uint64_t for_us) {
        std::unique_lock<std::mutex> lock(mutex);
        began_us = disk::now_us();
        until_us = began_us + for_us;
        bench::worker_held = true;
        while (!over) {
            const std::uint64_t seen = disk::now_us();
            if (gone.wait_for(lock, kLoopStands) == std::cv_status::timeout && disk::now_us() == seen) {
                disk::advance_us(until_us - seen);
                break;
            }
        }
        over = true;
        bench::worker_held = false;
        return 0;
    }
    // In the loop's thread, at each millisecond.
    void let_go_when_due() {
        {
            const std::lock_guard<std::mutex> lock(mutex);
            if (until_us == 0 || over || disk::now_us() < until_us) return;
            over = true;
            bench::worker_held = false;
        }
        gone.notify_all();
        bench::let_worker_run();
    }
};

std::unique_ptr<Held> held;
std::vector<std::uint64_t> ticks_us;

void on_centisecond() {
    ticks_us.push_back(disk::now_us());
    nvm_store_tick();
}

class LoopTest : public testing::Test {
protected:
    void SetUp() override {
        static const std::uint64_t no_mac[MBX_N_IF] = {};
        const image_identity image = {.none = true, .value = 0};
        testing::internal::CaptureStdout();
        disk::reset();
        held = std::make_unique<Held>();
        ticks_us.clear();
        ASSERT_EQ(bench::start(), "");
        ASSERT_TRUE(bench::save(1));
        fabric = fabric_model_new();
        fabric->on_ms = [](fabric_model*) {
            disk::advance_us(1000);
            held->let_go_when_due();
        };
        ASSERT_EQ(bus_attach(fabric_model_open(fabric), &image), nullptr);
        old_records old;
        ASSERT_TRUE(fresh_mailbox(&old));
        ctrl_loop_init(&loop);
        ASSERT_TRUE(ctrl_loop_add_tick(&loop, on_centisecond));
        ASSERT_TRUE(ctrl_loop_set_step(&loop, nvm_store_step, nullptr, nvm_store_clock, nullptr));
        ASSERT_TRUE(ctrl_loop_open(&loop, 0, no_mac));
    }
    void TearDown() override {
        disk::hook = nullptr;
        bus_detach();
        bench::stop();
        fabric_model_free(fabric);
    }
    // The n-th call of a kind from now on is held.
    void hold(Op op, std::uint64_t ms) {
        auto first = std::make_shared<std::atomic<bool>>(true);
        disk::hook = [op, ms, first](const Call& call) { return call.op == op && first->exchange(false) ? held->wait(ms * 1000) : 0; };
    }
    // Passes until `end`, and none of them may take longer than the service step.
    void pass_until(const std::function<bool()>& end) {
        for (unsigned passes = 0; passes < 100000 && !end(); ++passes) {
            ASSERT_EQ(bus_pass(), BUS_GO);
            const std::uint64_t began = disk::now_us();
            const unsigned served = ctrl_loop_service(&loop);
            longest_us = std::max(longest_us, disk::now_us() - began);
            bench::let_worker_run();
            if (served == 0) mbx_hal_wait();
        }
        ASSERT_TRUE(end());
    }
    void expect_ticks_in_time() {
        EXPECT_LT(longest_us, kServiceStepUs) << "a pass of the loop waited";
        ASSERT_GT(ticks_us.size(), 100u);
        for (std::size_t i = 1; i < ticks_us.size(); ++i)
            ASSERT_EQ(ticks_us[i] - ticks_us[i - 1], 10000u) << "tick " << i << " at " << ticks_us[i];
    }
    fabric_model* fabric = nullptr;
    ctrl_loop loop;
    std::uint64_t longest_us = 0;
};

struct Case {
    const char* name;
    Op op;
    std::uint64_t ms;
};

class HeldTest : public LoopTest, public testing::WithParamInterface<Case> {};

TEST_P(HeldTest, TheLoopGoesOnAndTheSaveWaits) {
    const Case& held_for = GetParam();
    hold(held_for.op, held_for.ms);
    const unsigned saved = nvm_store_status()->commits_ok;
    bench::change(2);
    const bench::State wanted = bench::state();
    std::uint64_t saved_us = 0;
    pass_until([&] {
        if (saved_us == 0 && nvm_store_status()->commits_ok != saved) saved_us = disk::now_us();
        return saved_us != 0 || nvm_store_status()->commits_failed != 0;
    });
    EXPECT_EQ(nvm_store_status()->commits_failed, 0u);
    EXPECT_TRUE(held->over);
    EXPECT_GE(held->until_us - held->began_us, held_for.ms * 1000);
    EXPECT_GE(saved_us, held->until_us) << "said to be saved while the disk still held it";
    EXPECT_LE(saved_us, held->until_us + 2000000);
    expect_ticks_in_time();
    EXPECT_GE(ticks_us.size(), held_for.ms / 10);
    if (held_for.op == Op::Sync) {
        EXPECT_EQ(saved_state_counts().longest_sync_us, held_for.ms * 1000);
    }
    disk::hook = nullptr;
    bench::stop();
    EXPECT_THAT(testing::internal::GetCapturedStdout(), testing::Not(testing::HasSubstr("held a write")));
    disk::power_cut([](std::size_t, std::size_t) { return std::size_t{0}; });
    ASSERT_EQ(bench::start(), "");
    EXPECT_EQ(bench::state(), wanted);
}

INSTANTIATE_TEST_SUITE_P(For, HeldTest,
                         testing::Values(Case{"Sync3s", Op::Sync, 3000}, Case{"Sync29s", Op::Sync, 29000},
                                         Case{"Erase3s", Op::Write, 3000}, Case{"Erase29s", Op::Write, 29000}),
                         [](const auto& row) { return std::string(row.param.name); });

// Above the store's limit: given up after three tries, named in the log, and the next change is saved.
TEST_F(LoopTest, AboveTheLimitTheChangeIsGivenUpAndNamed) {
    hold(Op::Sync, 40000);
    bench::change(2);
    pass_until([] { return held->over; });
    EXPECT_EQ(nvm_store_status()->commits_failed, 3u);
    EXPECT_EQ(nvm_store_status()->abandoned, 1u);
    EXPECT_EQ(nvm_store_status()->commits_ok, 1u);
    disk::hook = nullptr;
    const unsigned failed = nvm_store_status()->commits_failed;
    bench::change(3);
    const bench::State wanted = bench::state();
    pass_until([] { return nvm_store_status()->commits_ok == 2; });
    EXPECT_EQ(nvm_store_status()->commits_failed, failed);
    expect_ticks_in_time();
    bench::stop();
    EXPECT_THAT(testing::internal::GetCapturedStdout(),
                testing::HasSubstr("saved state: /disk/state held a write for 40000 ms, the store waits 30000 ms: that save failed, "
                                   "and the change is given up until the next one\n"));
    disk::power_cut([](std::size_t, std::size_t) { return std::size_t{0}; });
    ASSERT_EQ(bench::start(), "");
    EXPECT_EQ(bench::state(), wanted);
}

// A little above it: the second try finds the disk well again.
TEST_F(LoopTest, ALittleAboveTheLimitTheSecondTrySaves) {
    hold(Op::Sync, 30500);
    bench::change(2);
    pass_until([] { return nvm_store_status()->commits_ok == 2 || nvm_store_status()->abandoned != 0; });
    EXPECT_EQ(nvm_store_status()->commits_failed, 1u);
    EXPECT_EQ(nvm_store_status()->commits_ok, 2u);
    expect_ticks_in_time();
    EXPECT_THAT(testing::internal::GetCapturedStdout(),
                testing::HasSubstr("held a write for 30500 ms, the store waits 30000 ms: that save failed\n"));
}

}  // namespace
