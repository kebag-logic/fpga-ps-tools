// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
//
// test_kill.cpp: the layer's ADP on the back end, killed before every call it
// makes to the fabric or to Linux, then started again.
//
// The fabric and Linux go on alone in between, 7 ms or 5 s, so that the old
// timer expires before, during or after the second start. The new start must
// behave as the first after a load: ENTITY_AVAILABLE when its own TMR_DELAY
// expires (Milan v1.2 Table 5.50), and not for the old one.

#include <gtest/gtest.h>

#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

extern "C" {
#include "bus.h"
#include "ctrl_app.h"
#include "fresh.h"
}
#include "fabric_model.h"

namespace {

constexpr uint64_t kEntity = 0x1122334455667788ull;
constexpr uint32_t kDelayMostMs = 4000, kTickMs = 10;
constexpr uint32_t kStartMs = 1000, kDiscoverAtMs = kStartMs + 15;  // NOW_MS
constexpr uint32_t kHostAlive = 0x2C / 4;

// What a run tells the test, in shared memory
struct Seen {
    uint32_t started_ms;
    uint32_t started_calls;       // the start is over
    uint32_t two_cycles_calls;    // two records served after it
    uint32_t sent_calls;          // ENTITY_AVAILABLE has left
    uint32_t centiseconds;
};
Seen* seen;

// The control program: from a new process to one centisecond after its first frame.
int program(fabric_model* fabric) {
    static const adp_entity entity = {
        .entity_id = kEntity, .entity_model_id = 1, .mac = 0x001B921122AAull, .entity_capabilities = 0xC588u,
        .talker_stream_sources = 1, .talker_capabilities = 0x4801u, .listener_stream_sinks = 1,
        .listener_capabilities = 0x4801u, .identify_control_index = 0,
    };
    static ctrl_app app;
    alignas(std::max_align_t) static uint8_t arena[1024];
    static const ctrl_pool_class classes[] = {{32u, 8u}};
    const image_identity image = {true, 0};
    ctrl_app_config config = {};
    config.entity = &entity;
    config.arena = arena;
    config.arena_bytes = sizeof arena;
    config.classes = classes;
    config.n_classes = 1;

    *seen = {};
    seen->started_ms = fabric->box->now_ms;
    const uint32_t sent = fabric->box->tx_sent;
    if (std::freopen("/dev/null", "w", stdout) == nullptr || bus_attach(fabric_model_open(fabric), &image) != nullptr ||
        !fresh_mailbox(nullptr) || !ctrl_app_compose(&app, &config) ||
        !ctrl_loop_add_tick(&app.loop, [] { seen->centiseconds++; }) || !ctrl_app_open(&app, &config)) {
        return 2;
    }
    seen->started_calls = fabric->calls;
    uint32_t after_frame = 0;
    while (fabric->box->now_ms - seen->started_ms < 2 * kDelayMostMs) {
        if (bus_pass() != BUS_GO) {
            return 3;
        }
        ctrl_loop_step(&app.loop);
        if (seen->two_cycles_calls == 0 && seen->centiseconds == 2) {
            seen->two_cycles_calls = fabric->calls;
        }
        if (seen->sent_calls == 0 && fabric->box->tx_sent != sent) {
            seen->sent_calls = fabric->calls;
            after_frame = seen->centiseconds;
        }
        if (seen->sent_calls != 0 && seen->centiseconds > after_frame) {
            return 0;
        }
    }
    return 4;
}

int start(fabric_model* fabric) {
    int status = 0;
    const pid_t child = fork();
    if (child == 0) {
        _exit(program(fabric));
    }
    waitpid(child, &status, 0);
    return status;
}

// A controller asks while the program runs: the receive ring is served, too
void send_discover(fabric_model* fabric) {
    if (fabric->box->now_ms != kDiscoverAtMs) {
        return;
    }
    uint8_t frame[82] = {0x91, 0xE0, 0xF0, 0x01, 0x00, 0x00, 0x02, 0, 0, 0, 0, 1, 0x22, 0xF0, 0xFA, 0x02, 0x00, 56};
    mbx_model_rx(fabric->box, frame, sizeof frame, 0);
}

// What the datapath plays from, as an earlier, whole start would have left it
void publish(fabric_model* fabric) {
    for (unsigned word = 0; word < sizeof fabric->box->pub / 4; ++word) {
        (&fabric->box->pub[0][0])[word] = 0xA5000000u | word;
    }
    for (unsigned word = 0; word < sizeof fabric->box->face / 4; ++word) {
        (&fabric->box->face[0][0])[word] = 0x5A000000u | word;
    }
}

fabric_model* new_fabric() {
    fabric_model* fabric = fabric_model_new();
    mbx_model_set_link(fabric->box, 0, true);
    publish(fabric);
    fabric_model_advance(fabric, kStartMs);
    fabric->on_ms = send_discover;
    return fabric;
}

void kill_and_start_again(uint32_t kill_at, uint32_t dead_ms) {
    SCOPED_TRACE("killed before call " + std::to_string(kill_at) + ", dead for " + std::to_string(dead_ms) + " ms");
    fabric_model* fabric = new_fabric();
    const mbx_model untouched = *fabric->box;
    fabric->kill_at = kill_at;
    int status = start(fabric);
    ASSERT_TRUE(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL) << "not killed there";
    fabric->kill_at = 0;

    const int32_t came = fabric->came;
    const bool armed = !fabric->masked;
    fabric_model_advance(fabric, dead_ms);
    EXPECT_LE(fabric->came - came, armed ? 1 : 0) << "an interrupt storm without a program";

    const uint32_t alive = fabric->chi[kHostAlive], sent = fabric->box->tx_sent, commands = fabric->box->tmr_ops;
    status = start(fabric);
    ASSERT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0) << "the new start ended with " << status;
    EXPECT_GT(fabric->chi[kHostAlive], alive);

    const mbx_model_tx* frame = mbx_model_tx_frame(fabric->box, sent);
    ASSERT_NE(frame, nullptr);
    ASSERT_EQ(frame->bytes[15] & 0x0F, 0) << "the first frame is no ENTITY_AVAILABLE";
    EXPECT_EQ(fabric->box->tx_sent, sent + 1);
    // The fabric's own record of the last delay that the new program asked for before the frame
    uint32_t deadline = 0;
    for (uint32_t k = commands; k < fabric->box->tmr_ops; ++k) {
        const struct mbx_model_tmr_op* op = mbx_model_tmr_op(fabric->box, k);
        ASSERT_NE(op, nullptr);
        if (op->op == 1 && op->slot == 0 && op->deadline_ms <= seen->started_ms + kDelayMostMs) {
            deadline = op->deadline_ms;
        }
    }
    ASSERT_NE(deadline, 0u) << "no TMR_DELAY";
    EXPECT_EQ(frame->now_ms, deadline) << "ENTITY_AVAILABLE for another timer than the new one";
    EXPECT_NEAR(seen->centiseconds, (fabric->box->now_ms - seen->started_ms) / kTickMs, 1) << "centiseconds";

    EXPECT_EQ(std::memcmp(fabric->box->pub, untouched.pub, sizeof untouched.pub), 0) << "a publication has changed";
    EXPECT_EQ(std::memcmp(fabric->box->face, untouched.face, sizeof untouched.face), 0) << "the face block has changed";
    fabric_model_free(fabric);
}

class KillTest : public testing::TestWithParam<uint32_t> {
 protected:
    static void SetUpTestSuite() {
        seen = static_cast<Seen*>(mmap(nullptr, sizeof(Seen), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0));
        ASSERT_NE(seen, MAP_FAILED);
        fabric_model* fabric = new_fabric();
        const int status = start(fabric);
        ASSERT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0) << "the program does not run at all: " << status;
        whole = *seen;
        whole_calls = fabric->calls;
        ASSERT_GT(fabric->box->tx[0].now_ms, kDiscoverAtMs + 2 * kTickMs) << "the delay is too short to kill in it";
        std::printf("  the whole run: %u ms, %u calls\n", fabric->box->now_ms - kStartMs, whole_calls);
        ASSERT_EQ(fabric->box->ch[0].rx_pass, 1) << "ENTITY_DISCOVER did not arrive";
        fabric_model_free(fabric);
    }
    static void TearDownTestSuite() { munmap(seen, sizeof(Seen)); }

    static void kill_from_to(uint32_t from, uint32_t to) {
        ASSERT_LT(from + 20, to) << "no cycle there";
        for (uint32_t k = from; k <= to && !HasFailure(); ++k) {
            kill_and_start_again(k, GetParam());
        }
        std::printf("  killed before each of the calls %u to %u\n", from, to);
    }

    static Seen whole;
    static uint32_t whole_calls;
};
Seen KillTest::whole;
uint32_t KillTest::whole_calls;

TEST_P(KillTest, InTheStart) { kill_from_to(1, whole.started_calls); }
TEST_P(KillTest, InTheFirstTwoCycles) { kill_from_to(whole.started_calls + 1, whole.two_cycles_calls); }
// From asleep before the timer's record to asleep behind the frame it sends
TEST_P(KillTest, InTheCycleThatSends) { kill_from_to(whole.sent_calls - 120, whole_calls); }

INSTANTIATE_TEST_SUITE_P(DeadFor, KillTest, testing::Values(7u, 5000u),
                         [](const testing::TestParamInfo<uint32_t>& info) { return std::to_string(info.param) + "ms"; });

}  // namespace
