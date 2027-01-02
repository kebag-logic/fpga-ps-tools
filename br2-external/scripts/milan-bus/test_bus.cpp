// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
//
// test_bus.cpp: the back end on the fabric's model: what it refuses, the cycle
// of an interrupt, the epoch, the order of the stores.
//
// Offsets and values are written out from MAILBOX_CONTRACT.md, CHI_CONTRACT.md
// and REGISTER_MAP.md, not taken from a header that the back end uses.

#include <gtest/gtest.h>

#include <cstring>
#include <functional>
#include <string>
#include <vector>

extern "C" {
#include "bus.h"
#include "ctrl_loop.h"
#include "ctrl_plat_io.h"
#include "fresh.h"
#include "mbx.h"
#include "mbx_hal.h"
}
#include "fabric_model.h"

namespace {

constexpr uint32_t kIrqEnable = 0x00C, kTickCtl = 0x018, kEvtHead = 0x060, kEvtTail = 0x064;
constexpr uint32_t kAdpTxHead = 0x108, kAdpTxRing = 0x1400, kAdpTxBytes = 0x200;
constexpr uint32_t kChiIrqStatus = 0x020, kChiIrqEnable = 0x024, kHostAlive = 0x02C;
constexpr uint32_t kRstEpoch = 0x720;
constexpr uint32_t kTickMs = 10, kBoundMs = 12;
constexpr image_identity kNoIdentity = {true, 0};

uint32_t centiseconds;
unsigned frames;
uint8_t last_byte;  // of the last frame
bool takes_frames;
const struct port* under;  // what a changed port of one test stands on

class BusTest : public testing::Test {
 protected:
    void SetUp() override {
        fabric = fabric_model_new();
        hardware = fabric_model_open(fabric);
        frames = 0;
        takes_frames = true;
    }
    // An ENTITY_DISCOVER from the network
    void receive(uint8_t last) {
        uint8_t frame[82] = {0x91, 0xE0, 0xF0, 0x01, 0x00, 0x00, 0x02, 0, 0, 0, 0, 1, 0x22, 0xF0, 0xFA, 0x02, 0x00, 56};
        frame[59] = last;
        ASSERT_TRUE(mbx_model_rx(fabric->box, frame, sizeof frame, 0));
        fabric_model_interrupt(fabric);
    }
    // An MSRPDU
    void receive_srp(uint8_t last) {
        uint8_t frame[60] = {0x01, 0x80, 0xC2, 0x00, 0x00, 0x0E, 0x02, 0, 0, 0, 0, 1, 0x22, 0xEA};
        frame[59] = last;
        ASSERT_TRUE(mbx_model_rx(fabric->box, frame, sizeof frame, 0));
        fabric_model_interrupt(fabric);
    }
    // The program's tallies go on over the cases
    uint32_t held_rests() const { return bus_counts().held_rests - before.held_rests; }
    uint32_t busy_rests() const { return bus_counts().busy_rests - before.busy_rests; }
    void TearDown() override {
        bus_detach();
        fabric_model_free(fabric);
    }
    void attach() { ASSERT_EQ(bus_attach(hardware, &kNoIdentity), nullptr); }
    // Attached, a fresh mailbox, and the layer's loop with its tick
    void open_loop() {
        attach();
        open_attached();
    }
    void open_attached() {
        static const uint64_t no_mac[MBX_N_IF] = {};
        ASSERT_TRUE(fresh_mailbox(&old));
        ctrl_loop_init(&loop);
        centiseconds = 0;
        ASSERT_TRUE(ctrl_loop_add_tick(&loop, [] { centiseconds++; }));
        for (const unsigned channel : {0u, 4u}) {  // ADP and SRP, the first and the last
            ASSERT_TRUE(ctrl_loop_bind_rx(&loop, channel, [](void*, const mbx_frame* frame) {
                frames++;
                last_byte = frame->bytes[59];
            }, nullptr));
        }
        ctrl_loop_set_rx_ready(&loop, 0, [](void*) { return takes_frames; });
        ASSERT_TRUE(ctrl_loop_open(&loop, 0, no_mac));
        fabric->trace_used = 0;
    }
    void turn(unsigned passes = 1) {
        while (passes--) {
            ASSERT_EQ(bus_pass(), BUS_GO);
            ctrl_loop_step(&loop);
        }
    }
    // Turn until a wait has ended; the record that ended it is not served yet
    void sleep_once() {
        const uint32_t from = fabric->trace_used;
        for (int i = 0; i < 20 && find(CALL_WOKEN, BLOCK_CHI, 0, from) < 0; ++i) {
            turn();
        }
        ASSERT_GE(find(CALL_WOKEN, BLOCK_CHI, 0, from), 0) << "the loop never slept";
    }
    void sleep_and_serve() {
        sleep_once();
        turn();
        ASSERT_EQ(centiseconds, fabric->box->now_ms / kTickMs);
    }
    // Index of the first such call from `from` on, or -1
    long find(call what, block where, uint32_t offset, uint32_t from = 0) const {
        for (uint32_t i = from; i < fabric->trace_used; ++i) {
            const trace_entry& t = fabric->trace[i];
            if (t.call == what && t.block == where && t.offset == offset) {
                return i;
            }
        }
        return -1;
    }
    unsigned count(call what, block where, uint32_t offset) const {
        unsigned n = 0;
        for (uint32_t i = 0; i < fabric->trace_used; ++i) {
            const trace_entry& t = fabric->trace[i];
            n += t.call == what && t.block == where && t.offset == offset;
        }
        return n;
    }
    // The program ends with "STOP: <says>" and makes no call to the fabric
    void expect_stop(const std::function<void()>& use, const std::string& says) {
        const uint32_t calls = fabric->calls;
        EXPECT_EXIT({
            use();
            std::fprintf(stderr, "went on after %u calls", fabric->calls - calls);
            std::exit(0);
        }, testing::ExitedWithCode(1), "STOP: " + says);
        EXPECT_EQ(fabric->calls, calls) << "the refused access reached the fabric";
    }

    fabric_model* fabric = nullptr;
    const struct port* hardware = nullptr;
    ctrl_loop loop;
    struct old_records old = {};
    const struct bus_counts before = bus_counts();
};
using BusDeathTest = BusTest;

// ---- the identity ------------------------------------------------------------

struct WrongWord {
    const char* name;
    std::function<void(fabric_model*)> plant;
    const char* says;
};

class WrongWordTest : public BusTest, public testing::WithParamInterface<WrongWord> {};

TEST_P(WrongWordTest, IsRefusedByName) {
    GetParam().plant(fabric);
    const char* why = bus_attach(hardware, &kNoIdentity);
    ASSERT_NE(why, nullptr) << "accepted";
    EXPECT_EQ(std::string(why).rfind(GetParam().says, 0), 0u) << why;
    for (uint32_t i = 0; i < fabric->trace_used; ++i) {
        EXPECT_NE(fabric->trace[i].call, CALL_STORE) << "a write before all checks were good";
        EXPECT_NE(fabric->trace[i].block, BLOCK_MBX) << "the mailbox before all checks were good";
    }
}

std::function<void(fabric_model*)> chi(uint32_t offset, uint32_t value) {
    return [=](fabric_model* f) { f->chi[offset / 4] = value; };
}

INSTANTIATE_TEST_SUITE_P(, WrongWordTest, testing::Values(
    WrongWord{"CsrId", [](fabric_model* f) { f->csr_id = 0; }, "CSR ID is 0x00000000, not 0x4d494c4e"},
    WrongWord{"AllFabricVersion", [](fabric_model* f) { f->csr_version = 0x00020060; }, "CSR VERSION has the major 2, not 3"},
    WrongWord{"NewerVersion", [](fabric_model* f) { f->csr_version = 0x00040060; }, "CSR VERSION has the major 4, not 3"},
    WrongWord{"ChiMagic", chi(0x000, 0x43490200), "CHI_ID is 0x43490200"},
    WrongWord{"ChiOldMajor", chi(0x000, 0x43480100), "CHI_ID has the major 1, not 2"},
    WrongWord{"ChiNewMajor", chi(0x000, 0x43480300), "CHI_ID has the major 3, not 2"},
    WrongWord{"HostWishbone", chi(0x004, 0x00006410), "CHI_HOST is 0x00006410"},
    WrongWord{"HostSoftCore", chi(0x004, 0x00006401), "CHI_HOST is 0x00006401"},
    WrongWord{"HostOtherClock", chi(0x004, 0x00003211), "CHI_HOST is 0x00003211"},
    WrongWord{"ImageHasIdentity", chi(0x010, 0x1), "CHI_BUILD is 0000000000000001: the image has an identity"},
    WrongWord{"FeatureAllFabric", chi(0x008, 0x4), "CHI_FEATURES has ALL_FABRIC"},
    WrongWord{"DirectoryEmpty", chi(0x018, 0), "CHI_DIR has no block csr"},
    WrongWord{"DirectoryTooLong", chi(0x018, 17), "CHI_DIR_COUNT is 17"},
    WrongWord{"DirectoryNoMailbox", chi(0x110, 0x80FF0007), "CHI_DIR has no block mbx"},
    WrongWord{"DirectoryMailboxAbsent", chi(0x110, 0x00FF0002), "CHI_DIR: the image does not carry the block mbx"},
    WrongWord{"DirectoryMailboxMoved", chi(0x114, 0x104000), "CHI_DIR: the block mbx is not at 0x100000"},
    WrongWord{"DirectoryMailboxSmaller", chi(0x118, 0x4000), "CHI_DIR: the block mbx has not 0x8000 bytes"},
    WrongWord{"DirectoryChiMoved", chi(0x134, 0x130000), "CHI_DIR: the block chi is not at 0x120000"},
    WrongWord{"DirectoryCsrSmaller", chi(0x108, 0x8000), "CHI_DIR: the block csr has not 0x10000 bytes"}),
    [](const testing::TestParamInfo<WrongWord>& info) { return info.param.name; });

TEST_F(BusTest, AnotherMinorIsNoReason) {
    fabric->chi[0] = 0x43480201;
    EXPECT_EQ(bus_attach(hardware, &kNoIdentity), nullptr);
}

TEST_F(BusTest, ImageIdentityIsCompared) {
    const image_identity wanted = {false, 0x0123456789ABCDEFull};
    EXPECT_STREQ(bus_attach(hardware, &wanted), "CHI_BUILD is 0: the image has no identity");
    fabric->chi[0x10 / 4] = 0x89ABCDEF;
    fabric->chi[0x14 / 4] = 0x01234567;
    EXPECT_EQ(bus_attach(hardware, &wanted), nullptr);
    fabric->chi[0x14 / 4] = 0x01234568;
    EXPECT_STREQ(bus_attach(hardware, &wanted), "CHI_BUILD is 0123456889abcdef, not 0123456789abcdef");
    fabric->chi[0x14 / 4] = 0x01234567;
    fabric->chi[0x10 / 4] = 0x89ABCDEE;
    EXPECT_STREQ(bus_attach(hardware, &wanted), "CHI_BUILD is 0123456789abcdee, not 0123456789abcdef");
}

TEST_F(BusTest, EachWordIsNamedBeforeItsFirstRead) {
    testing::internal::CaptureStdout();
    attach();
    const std::string log = testing::internal::GetCapturedStdout();
    size_t at = 0;
    for (const char* line : {"read CSR ID\n  0x4d494c4e\n", "read CSR VERSION\n  0x00030060\n", "read CHI_ID\n  0x43480200\n",
                             "read CHI_HOST\n  0x00006411\n", "read CHI_BUILD_HI\n  0x00000000\n",
                             "read CHI_BUILD_LO\n  0x00000000\n", "the image has no identity, going on as told\n",
                             "attached, RST_EPOCH 1\n"}) {
        const size_t found = log.find(line, at);
        ASSERT_NE(found, std::string::npos) << line << "is missing or out of order in:\n" << log;
        at = found;
    }
}

// ---- what the five calls refuse ----------------------------------------------

TEST_F(BusDeathTest, NoAccessBeforeTheChecks) {
    expect_stop([] { mbx_hal_read32(0); }, "read of mailbox offset: the fabric is not attached");
    expect_stop([] { mbx_hal_write32(kIrqEnable, 1); }, "write to mailbox offset: the fabric is not attached");
    expect_stop([] { ctrl_plat_io_read32(0x90000000); }, "read of address: the fabric is not attached");
    expect_stop([] { ctrl_plat_io_write32(0x90120024, 1); }, "write to address: the fabric is not attached");
    expect_stop([] { mbx_hal_wait(); }, "wait: the fabric is not attached");
    expect_stop([] { bus_pass(); }, "service pass: the fabric is not attached");
    fabric->csr_id = 0;
    ASSERT_NE(bus_attach(hardware, &kNoIdentity), nullptr);
    expect_stop([] { mbx_hal_read32(0); }, "read of mailbox offset: the fabric is not attached");
    fabric->csr_id = 0x4D494C4E;
    attach();
    bus_detach();
    expect_stop([] { mbx_hal_read32(0); }, "read of mailbox offset: the fabric is not attached");
}

TEST_F(BusDeathTest, NoAccessBesideTheBlocks) {
    attach();
    expect_stop([] { mbx_hal_write32(0x8000, 1); }, "write to mailbox offset 0x8000: not a word of the mailbox");
    expect_stop([] { mbx_hal_write32(0xFFFFFFFC, 1); }, "write to mailbox offset 0xfffffffc: not a word of the mailbox");
    expect_stop([] { mbx_hal_write32(0x00D, 1); }, "write to mailbox offset 0xd: not a word of the mailbox");
    expect_stop([] { mbx_hal_read32(0x90000720); }, "read of mailbox offset 0x90000720: not a word of the mailbox");
    expect_stop([] { ctrl_plat_io_read32(0x90100060); }, "read of address 0x90100060: not a CSR or CHI register");
    expect_stop([] { ctrl_plat_io_read32(0x90010000); }, "read of address 0x90010000: not a CSR or CHI register");
    expect_stop([] { ctrl_plat_io_read32(0x90121000); }, "read of address 0x90121000: not a CSR or CHI register");
    expect_stop([] { ctrl_plat_io_read32(0x720); }, "read of address 0x720: not a CSR or CHI register");
    expect_stop([] { ctrl_plat_io_write32(0x90000721, 1); }, "write to address 0x90000721: not a CSR or CHI register");
    expect_stop([] { ctrl_plat_io_write32(0x90120028, 0x524C4F44); }, "write to CHI_RELOAD");
}

TEST_F(BusTest, TheLastWordOfEachBlockIsReached) {
    attach();
    fabric->trace_used = 0;
    mbx_hal_write32(0x7FFC, 1);
    ctrl_plat_io_read32(0x9000FFFC);
    ctrl_plat_io_write32(0x90120FFC, 2);
    EXPECT_EQ(find(CALL_STORE, BLOCK_MBX, 0x7FFC), 0);
    EXPECT_EQ(find(CALL_LOAD, BLOCK_CSR, 0xFFFC), 1);
    EXPECT_EQ(find(CALL_STORE, BLOCK_CHI, 0xFFC), 2);
    EXPECT_EQ(ctrl_plat_io_read32(0x90000720), 1u);
    EXPECT_EQ(ctrl_plat_io_read32(0x90120000), 0x43480200u);
}

// ---- the cycle of an interrupt -----------------------------------------------

// Every record of the event ring is served in the millisecond that posted it.
TEST_F(BusTest, EachTickIsServedWhenItComes) {
    open_loop();
    unsigned served = 0;
    uint32_t last_tail = 0;
    for (int i = 0; i < 100; ++i) {
        turn();
    }
    for (uint32_t i = 0; i < fabric->trace_used; ++i) {
        const trace_entry& t = fabric->trace[i];
        if (t.call == CALL_STORE && t.block == BLOCK_MBX && t.offset == kEvtTail && t.value != last_tail) {
            last_tail = t.value;
            EXPECT_EQ(t.at_ms, ++served * kTickMs) << "tick " << served << " was not served in its millisecond";
        }
    }
    ASSERT_GE(served, 30u);
    EXPECT_EQ(centiseconds, served);
    EXPECT_EQ(bus_counts().timeouts, before.timeouts) << "a healthy run never ends a wait by its bound";
    EXPECT_EQ(held_rests() + busy_rests(), 0u);
}

// The ring holds 16 records; while it is full the ticks are merged into one
// record whose COUNT is above 1. The program was away for 255 ms.
TEST_F(BusTest, TicksMergedByAFullRingAreAllCounted) {
    open_loop();
    fabric_model_advance(fabric, 255);
    ASSERT_EQ(static_cast<uint16_t>(fabric->box->evt_head - fabric->box->evt_tail), 64u) << "the ring is not full";
    const uint16_t served_from = fabric->box->evt_tail;
    sleep_once();  // all is served before the first wait
    const unsigned records = static_cast<uint16_t>(fabric->box->evt_tail - served_from) / 4u;
    EXPECT_EQ(fabric->box->now_ms, 255u) << "more than one rest behind a long absence";
    EXPECT_EQ(centiseconds, 25u);
    EXPECT_LT(records, 25u) << "no record with a COUNT above 1: the case was not made";
}

// Serve, look that the stores have arrived, arm, sleep, look at the epoch.
TEST_F(BusTest, OneCycleInItsOrder) {
    open_loop();
    sleep_once();
    fabric->trace_used = 0;
    sleep_once();
    const long served = find(CALL_STORE, BLOCK_MBX, kEvtTail);
    const long arrived = find(CALL_LOAD, BLOCK_CHI, kChiIrqStatus);
    const long armed = find(CALL_ARM, BLOCK_CHI, 0);
    const long asleep = find(CALL_WAIT, BLOCK_CHI, 0);
    const long woken = find(CALL_WOKEN, BLOCK_CHI, 0);
    ASSERT_TRUE(served >= 0 && arrived >= 0 && armed >= 0 && asleep >= 0 && woken >= 0);
    EXPECT_LT(served, arrived);
    EXPECT_EQ(arrived + 1, armed) << "the load must be the last access before arming";
    EXPECT_FALSE(fabric->trace[armed].line) << "armed while a served record still held the line";
    EXPECT_EQ(armed + 1, asleep);
    EXPECT_EQ(asleep + 1, woken);
    EXPECT_EQ(find(CALL_LOAD, BLOCK_CSR, kRstEpoch, woken), woken + 1) << "the epoch comes first after a wake";
    EXPECT_EQ(count(CALL_ARM, BLOCK_CHI, 0), 1u);
}

// A record that came after the last look at the ring: the level wakes at once.
TEST_F(BusTest, ARecordBeforeArmingIsNotLost) {
    open_loop();
    sleep_and_serve();
    mbx_model_set_link(fabric->box, 0, true);
    ASSERT_NE(mbx_hal_read32(kEvtHead), mbx_hal_read32(kEvtTail));
    const uint32_t before = fabric->box->now_ms, woken = bus_counts().interrupts;
    mbx_hal_wait();
    EXPECT_EQ(fabric->box->now_ms, before);
    EXPECT_EQ(bus_counts().interrupts, woken + 1);
}

TEST_F(BusTest, AnInterruptWithoutWorkOnlyReturnsEarly) {
    open_loop();
    sleep_and_serve();
    fabric->came++;  // as after a wake by the bound, when the interrupt comes just behind it
    const uint32_t before = fabric->box->now_ms, ticks = centiseconds;
    mbx_hal_wait();
    EXPECT_EQ(fabric->box->now_ms, before);
    for (int i = 0; i < 20; ++i) {
        sleep_and_serve();
    }
    EXPECT_EQ(centiseconds, ticks + 20);
}

// CHI-L07. Linux loses one interrupt and leaves 61 masked.
TEST_F(BusTest, AWakeThatNeverComesIsBounded) {
    open_loop();
    sleep_and_serve();
    const uint32_t timeouts = bus_counts().timeouts;
    fabric->lost = 1;
    fabric->trace_used = 0;
    while (bus_counts().timeouts == timeouts && fabric->trace_used < 1000) {
        turn();
    }
    ASSERT_EQ(bus_counts().timeouts, timeouts + 1);
    long asleep = -1, woken = -1;
    for (uint32_t i = 0; i < fabric->trace_used; ++i) {
        asleep = fabric->trace[i].call == CALL_WAIT ? i : asleep;
        woken = fabric->trace[i].call == CALL_WOKEN ? i : woken;
    }
    EXPECT_EQ(fabric->trace[woken].at_ms - fabric->trace[asleep].at_ms, kBoundMs);
    turn();
    EXPECT_EQ(centiseconds, fabric->box->now_ms / kTickMs) << "the record waited no longer than the bound";
    turn(30);
    EXPECT_EQ(bus_counts().timeouts, timeouts + 1) << "61 was not armed again";
}

TEST_F(BusDeathTest, ABrokenDeviceEndsTheProgram) {
    attach();
    bus_pass();
    fabric->arm_fails = true;
    EXPECT_EXIT(mbx_hal_wait(), testing::ExitedWithCode(1), "STOP: the interrupt cannot be switched on");
    fabric->arm_fails = false;
    fabric->wait_fails = true;
    EXPECT_EXIT(mbx_hal_wait(), testing::ExitedWithCode(1), "STOP: the interrupt's device does not answer");
}

TEST_F(BusDeathTest, AWaitWithoutAPassIsRefused) {
    open_loop();
    expect_stop([] { mbx_hal_wait(); }, "wait: no bus_pass since the last wait");
    sleep_once();
    expect_stop([] { mbx_hal_wait(); }, "wait: no bus_pass since the last wait");
}

// ---- time for the threads below ----------------------------------------------

constexpr uint32_t kRestUs = 500, kBusyMostUs = 7500, kServiceUs = 20000;

// A module that is not ready leaves its frame in the ring, and the line stays high.
TEST_F(BusTest, ARecordThatIsNotTakenDoesNotSpin) {
    open_loop();
    takes_frames = false;
    receive(1);
    const uint64_t began = fabric->linux_us;
    turn(2000);
    // At most three passes for a tick, and a rest in each other one
    const uint32_t ticks = static_cast<uint32_t>((fabric->linux_us - began) / 1000 / kTickMs);
    EXPECT_GE(ticks, 80u);
    EXPECT_GE(held_rests(), 2000u - 3 * (ticks + 1));
    EXPECT_LE(count(CALL_ARM, BLOCK_CHI, 0), ticks + 1) << "armed while the record held the line";
    EXPECT_NEAR(centiseconds, ticks, 1) << "the ticks wait behind the frame";
    EXPECT_EQ(frames, 0u);
    takes_frames = true;
    turn(2);
    EXPECT_EQ(frames, 1u);
}

// A frame for each pass, for ever. The ring is never empty, the loop never waits.
TEST_F(BusTest, ALoopWithoutAnEndOfWorkRests) {
    constexpr uint32_t kPassUs = 300, kPasses = 5000;
    open_loop();
    const uint64_t began = fabric->linux_us;
    uint64_t awake_since = began;
    uint32_t slept = 0;
    for (uint32_t i = 0; i < kPasses; ++i) {
        mbx_model_set_rate(fabric->box, 0, 255, 1);  // new tokens: the fabric's own limit is not the subject
        receive(1);
        const uint64_t start = fabric->linux_us;
        ASSERT_EQ(bus_pass(), BUS_GO);
        if (fabric->linux_us != start) {
            EXPECT_EQ(fabric->linux_us - start, kRestUs);
            EXPECT_LT(start - awake_since, kBusyMostUs + kPassUs);
            slept += kRestUs;
            awake_since = fabric->linux_us;
        }
        fabric_model_advance_us(fabric, kPassUs);
        ctrl_loop_step(&loop);
    }
    EXPECT_EQ(count(CALL_WAIT, BLOCK_CHI, 0), 0u) << "the case was not made";
    EXPECT_EQ(frames, kPasses);
    // More than the 5 % at which Linux itself stops a real-time thread, for 50 ms at once
    EXPECT_GT(slept * 20.0, static_cast<double>(fabric->linux_us - began));
}

// The layer plans its service step of 20 ms as ten passes, 2 ms each. With three
// rests of 0.5 ms it keeps it up to 1.85 ms, and 2 ms make 21.5: accepted, no more.
TEST_F(BusTest, TenBusyPassesStayInTheServiceStep) {
    for (const uint32_t away_us : {0u, 20000u, 1000000u}) {  // off the CPU before, for a thread above
        for (uint32_t pass_us = 50; pass_us <= 2000; pass_us += 50) {
            SCOPED_TRACE(std::to_string(away_us) + " us away, then passes of " + std::to_string(pass_us) + " us");
            open_loop();
            ASSERT_EQ(bus_pass(), BUS_GO);
            fabric_model_advance_us(fabric, away_us);
            std::vector<uint64_t> starts;
            const uint32_t rests = busy_rests();
            for (int i = 0; i < 400; ++i) {
                starts.push_back(fabric->linux_us);
                ASSERT_EQ(bus_pass(), BUS_GO);
                fabric_model_advance_us(fabric, pass_us);
            }
            for (size_t i = 10; i < starts.size(); ++i) {
                ASSERT_LE(starts[i] - starts[i - 10], pass_us <= 1850 ? kServiceUs : kServiceUs + 1500) << "from pass " << i - 10;
            }
            // The last stretch has no rest yet
            EXPECT_GE(((busy_rests() - rests + 1) * kRestUs) * 20u, fabric->linux_us - starts[0]) << "less than 5 % for the others";
        }
    }
}

// The line is held by a frame that is not taken, and each pass sends one: it was
// served, so the wait arms, and returns at once. Such a wait is no sleep.
TEST_F(BusTest, AWaitThatReturnsAtOncePaysNothing) {
    open_loop();
    takes_frames = false;
    receive(1);
    const uint8_t frame[82] = {0x91, 0xE0, 0xF0, 0x01, 0x00, 0x00, 0x02, 0, 0, 0, 0, 1, 0x22, 0xF0, 0xFA};
    const uint64_t began = fabric->linux_us;
    for (int i = 0; i < 5000; ++i) {
        ASSERT_EQ(bus_pass(), BUS_GO);
        fabric_model_advance_us(fabric, 100);
        ASSERT_EQ(mbx_tx_send(0, 0, frame, sizeof frame), MBX_STATUS_OK);
        ctrl_loop_step(&loop);
    }
    EXPECT_EQ(held_rests(), 0u) << "the case was not made";
    EXPECT_GE((busy_rests() + 1) * kRestUs * 20u, fabric->linux_us - began) << "less than 5 % for the others";
}

// A frame that comes just before the wait is armed for, and waits for nothing, if
// the loop has taken a frame or sent one since the last wait.
TEST_F(BusTest, AFrameTakenOrSentCountsAsServed) {
    const uint8_t frame[82] = {0x91, 0xE0, 0xF0, 0x01, 0x00, 0x00, 0x02, 0, 0, 0, 0, 1, 0x22, 0xF0, 0xFA};
    for (const bool sends : {false, true}) {
        SCOPED_TRACE(sends ? "sent" : "taken");
        TearDown();
        SetUp();
        open_loop();
        sleep_and_serve();
        fabric->came++;
        turn();  // a wake without a record: nothing is served since this wait
        ASSERT_EQ(bus_pass(), BUS_GO);
        if (sends) {
            ASSERT_EQ(mbx_tx_send(0, 0, frame, sizeof frame), MBX_STATUS_OK);
        } else {
            receive(1);
            ASSERT_NE(ctrl_loop_service(&loop), 0u);
        }
        receive(2);
        const uint64_t at = fabric->linux_us;
        const unsigned arms = count(CALL_ARM, BLOCK_CHI, 0);
        mbx_hal_wait();
        EXPECT_EQ(fabric->linux_us, at);
        EXPECT_EQ(count(CALL_ARM, BLOCK_CHI, 0), arms + 1);
        EXPECT_EQ(held_rests(), 0u);
    }
}

// At 115200 baud a line of the log takes some 2 ms, and the attach writes 17.
TEST_F(BusTest, ASlowConsoleAtTheStartCostsNoRest) {
    fabric->on_call = [](fabric_model* f) { f->linux_us += 2500; };
    attach();
    fabric->on_call = nullptr;
    open_attached();
    turn(300);
    EXPECT_EQ(held_rests() + busy_rests(), 0u);
}

// Ten seconds of ticks, a frame every 30 ms, and passes that take their time
TEST_F(BusTest, ANormalRunNeverRests) {
    open_loop();
    fabric->on_ms = [](fabric_model* f) {
        uint8_t frame[82] = {0x91, 0xE0, 0xF0, 0x01, 0x00, 0x00, 0x02, 0, 0, 0, 0, 1, 0x22, 0xF0, 0xFA, 0x02, 0x00, 56};
        if (f->box->now_ms % 30 == 4) {
            mbx_model_rx(f->box, frame, sizeof frame, 0);
        }
    };
    while (fabric->box->now_ms < 10000) {
        ASSERT_EQ(bus_pass(), BUS_GO);
        fabric_model_advance_us(fabric, 700);
        ctrl_loop_step(&loop);
    }
    EXPECT_GE(frames, 330u);
    EXPECT_GE(centiseconds, 999u);
    EXPECT_EQ(held_rests() + busy_rests(), 0u);
}

// ---- CHI_HOST_ALIVE and RST_EPOCH --------------------------------------------

TEST_F(BusTest, AliveCountsEachPassOnce) {
    fabric->chi[kHostAlive / 4] = 0xFFFFFFF0;  // where the last program stopped
    open_loop();
    std::vector<uint32_t> values;
    turn(50);
    for (uint32_t i = 0; i < fabric->trace_used; ++i) {
        if (fabric->trace[i].call == CALL_STORE && fabric->trace[i].block == BLOCK_CHI &&
            fabric->trace[i].offset != kChiIrqEnable) {
            ASSERT_EQ(fabric->trace[i].offset, kHostAlive);
            values.push_back(fabric->trace[i].value);
        }
    }
    ASSERT_EQ(values.size(), 50u);
    for (uint32_t k = 0; k < 50; ++k) {
        EXPECT_EQ(values[k], 0xFFFFFFF1u + k);
    }
}

TEST_F(BusDeathTest, AMovedEpochInSleepIsTold) {
    fabric_model_advance(fabric, 5000);
    open_loop();
    turn(20);
    fabric->on_ms = [](fabric_model* f) {
        if (f->rst_epoch == 1) {
            fabric_model_reset_datapath(f);
        }
    };
    sleep_once();
    ASSERT_LT(fabric->box->now_ms, 20u) << "the mailbox was not reset";
    expect_stop([] { mbx_hal_read32(0); }, "read of mailbox offset: RST_EPOCH has moved, attach again first");
    expect_stop([] { ctrl_plat_io_read32(0x90000000); }, "read of address: RST_EPOCH has moved");
    expect_stop([] { mbx_hal_wait(); }, "wait: RST_EPOCH has moved");
    const uint32_t alive = fabric->chi[kHostAlive / 4];
    EXPECT_EQ(bus_pass(), BUS_ATTACH_AGAIN);
    EXPECT_EQ(bus_pass(), BUS_ATTACH_AGAIN) << "told until it is done";
    EXPECT_EQ(fabric->chi[kHostAlive / 4], alive) << "a program that must attach again is not alive";
    const uint32_t attaches = bus_counts().attaches;
    testing::internal::CaptureStdout();
    ASSERT_EQ(bus_attach_again(), nullptr);
    EXPECT_EQ(testing::internal::GetCapturedStdout(), "") << "a slow console holds up CHI_HOST_ALIVE";
    EXPECT_EQ(bus_counts().attaches, attaches + 1);
    open_attached();
    turn(20);
    EXPECT_GE(centiseconds, 5u);
    EXPECT_EQ(fabric->chi[kHostAlive / 4], 20u) << "the register started again at 0";
}

TEST_F(BusTest, AnotherImageBehindTheResetIsRefused) {
    const image_identity wanted = {false, 0x42};
    fabric->chi[0x10 / 4] = 0x42;
    ASSERT_EQ(bus_attach(hardware, &wanted), nullptr);
    fabric_model_reset_datapath(fabric);
    fabric->chi[0x10 / 4] = 0x43;
    EXPECT_STREQ(bus_attach_again(), "CHI_BUILD is 0000000000000043, not 0000000000000042");
}

TEST_F(BusTest, AMovedEpochBetweenBusyPassesIsTold) {
    fabric->rst_epoch = 255;
    attach();
    EXPECT_EQ(bus_pass(), BUS_GO);
    fabric_model_reset_datapath(fabric);
    ASSERT_EQ(fabric->rst_epoch, 0u);
    EXPECT_EQ(bus_pass(), BUS_ATTACH_AGAIN);
}

// CHI_CONTRACT.md, "How a host attaches": the mailbox is opened, then its interrupt enabled
TEST_F(BusTest, TheInterruptComesBehindTheMailbox) {
    fabric->chi[kChiIrqEnable / 4] = 1;  // the last program was killed
    attach();
    ASSERT_TRUE(fresh_mailbox(&old));
    EXPECT_EQ(find(CALL_STORE, BLOCK_CHI, kChiIrqEnable) < find(CALL_STORE, BLOCK_MBX, kIrqEnable), true);
    EXPECT_EQ(fabric->chi[kChiIrqEnable / 4], 0u) << "enabled before the mailbox is open";
    EXPECT_EQ(bus_pass(), BUS_GO);
    EXPECT_EQ(fabric->chi[kChiIrqEnable / 4], 1u);
    bus_pass();
    EXPECT_EQ(count(CALL_STORE, BLOCK_CHI, kChiIrqEnable), 2u);
}

TEST_F(BusTest, DetachTakesTheLineDown) {
    open_loop();
    turn();
    EXPECT_EQ(fabric->chi[kChiIrqEnable / 4], 1u);
    fabric_model_advance(fabric, kTickMs);
    EXPECT_TRUE(fabric_model_line(fabric));
    bus_detach();
    EXPECT_FALSE(fabric_model_line(fabric));
}

// ---- the order of the stores -------------------------------------------------

// A frame whose every word is known: at its doorbell the ring holds all of it.
TEST_F(BusTest, TheWordsComeBeforeTheDoorbell) {
    open_loop();
    uint8_t frame[82];
    for (unsigned i = 0; i < sizeof frame; ++i) {
        frame[i] = static_cast<uint8_t>(i * 7 + 1);
    }
    for (unsigned n = 0; n < 3; ++n) {
        fabric->trace_used = 0;
        ASSERT_EQ(mbx_tx_send(0, 0, frame, sizeof frame), MBX_STATUS_OK);
        const long doorbell = find(CALL_STORE, BLOCK_MBX, kAdpTxHead);
        ASSERT_GE(doorbell, 0);
        EXPECT_EQ(static_cast<uint32_t>(doorbell) + 1, fabric->trace_used) << "a store behind the doorbell";
        std::vector<uint32_t> words;
        for (long i = 0; i < doorbell; ++i) {
            const trace_entry& t = fabric->trace[i];
            if (t.call == CALL_STORE && t.offset >= kAdpTxRing && t.offset < kAdpTxRing + kAdpTxBytes) {
                words.push_back(t.value);
            }
        }
        ASSERT_EQ(words.size(), 2u + 21u) << "two header words and 82 bytes";
        for (unsigned i = 0; i < 20; ++i) {
            const uint32_t word = frame[4 * i] | frame[4 * i + 1] << 8 | frame[4 * i + 2] << 16 |
                                  static_cast<uint32_t>(frame[4 * i + 3]) << 24;
            EXPECT_EQ(words[2 + i], word) << "word " << i;
        }
        const mbx_model_tx* sent = mbx_model_tx_frame(fabric->box, fabric->box->tx_sent - 1);
        ASSERT_NE(sent, nullptr);
        EXPECT_EQ(std::memcmp(sent->bytes, frame, sizeof frame), 0);
    }
}

// ---- a fresh mailbox ---------------------------------------------------------

TEST_F(BusTest, FreshMeansNoSourceAndNoOldRecord) {
    attach();
    ASSERT_TRUE(mbx_open());
    mbx_irq_enable(0x11F);
    mbx_filter_open(0x1F);
    mbx_tick_enable(true);
    for (unsigned slot = 0; slot < 16; ++slot) {
        mbx_timer_arm(slot, 1, 5 + slot);
    }
    fabric_model_advance(fabric, 12);  // some have expired, the ring has records, others run
    const unsigned records = static_cast<uint16_t>(fabric->box->evt_head - fabric->box->evt_tail) / 4u;
    ASSERT_GT(records, 0u);
    ASSERT_TRUE(fresh_mailbox(&old));
    EXPECT_EQ(old.events, records);
    EXPECT_EQ(old.frames, 0u);
    EXPECT_EQ(fabric->box->irq_enable, 0u);
    EXPECT_EQ(fabric->box->filter_en, 0u);
    EXPECT_EQ(fabric->box->tick_ctl, 0u);
    EXPECT_EQ(fabric->box->evt_head, fabric->box->evt_tail);
    const uint16_t head = fabric->box->evt_head;
    fabric_model_advance(fabric, 1000);
    EXPECT_EQ(fabric->box->evt_head, head) << "a timer or the tick still runs";
}

// Frames that came for the last program, and one for this.
TEST_F(BusTest, AnOldFrameIsNotServedAgain) {
    open_loop();
    turn();
    receive(1);
    receive(2);
    receive_srp(4);
    open_loop();  // a kill takes nothing with it: the program only starts again
    EXPECT_EQ(old.frames, 3u);
    turn(10);
    EXPECT_EQ(frames, 0u);
    receive(3);
    turn(3);
    EXPECT_EQ(frames, 1u);
    EXPECT_EQ(last_byte, 3);
    receive_srp(5);
    turn(3);
    EXPECT_EQ(frames, 2u);
    EXPECT_EQ(last_byte, 5);
}

TEST_F(BusTest, FreshRefusesAnotherContract) {
    attach();
    const port other = {[](block b, uint32_t offset) -> uint32_t {
        return b == BLOCK_MBX && offset == 0 ? 0x4D420305u : under->load(b, offset);
    }, hardware->store, hardware->arm, hardware->wait_irq, hardware->clock_us, hardware->sleep_us};
    under = hardware;
    ASSERT_EQ(bus_attach(&other, &kNoIdentity), nullptr);
    EXPECT_FALSE(fresh_mailbox(&old));
    bus_detach();
}

}  // namespace
