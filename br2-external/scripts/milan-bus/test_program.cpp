// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
//
// test_program.cpp: milan-bus as a whole on the fabric's model: its options, its
// start-up log, its end, and real time (CHI-L06) with the kernel's answers planted.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <sched.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>

extern "C" {
#include "report.h"
#include "uio.h"
int milan_bus_main(int count, char** text);
}
#include "fabric_model.h"

using testing::ContainsRegex;
using testing::HasSubstr;
using testing::Not;

namespace {

fabric_model* fabric;
const char* no_device;

struct Kernel {
    bool locks = true, schedules = true;
    int keeps_policy = SCHED_FIFO;
    int keeps_priority = 0;  // 0: the one that was asked for
    const char* status = "Name:\tmilan-bus\nVmLck:\t    1234 kB\n";
    long timer_step_ns = 1;
    unsigned line_takes_ms = 0;  // on the console; 0: no console
    int asked_policy = -1, asked_priority = -1;
} kernel;

}  // namespace

extern "C" {

const char UIO_NO_WINDOW[] = "no window";

const char* uio_open(const struct port** port) {
    *port = fabric_model_open(fabric);
    return no_device;
}

int __wrap_clock_getres(clockid_t clock, struct timespec* step) {
    *step = {0, kernel.timer_step_ns};
    return clock == CLOCK_MONOTONIC ? 0 : -1;
}
int __wrap_mlockall(int flags) {
    errno = ENOMEM;
    return kernel.locks && flags == (MCL_CURRENT | MCL_FUTURE) ? 0 : -1;
}
int __wrap_sched_setscheduler(pid_t, int policy, const struct sched_param* param) {
    kernel.asked_policy = policy;
    kernel.asked_priority = param->sched_priority;
    errno = EPERM;
    return kernel.schedules ? 0 : -1;
}
int __wrap_sched_getscheduler(pid_t) {
    return kernel.asked_policy == SCHED_FIFO ? kernel.keeps_policy : SCHED_OTHER;
}
int __wrap_sched_getparam(pid_t, struct sched_param* param) {
    param->sched_priority = kernel.keeps_priority ? kernel.keeps_priority : kernel.asked_priority;
    return 0;
}
int __wrap_isatty(int) { return kernel.line_takes_ms != 0; }
int __wrap_tcdrain(int) {
    fabric_model_advance(fabric, kernel.line_takes_ms);
    return 0;
}
FILE* __real_fopen(const char* path, const char* mode);
FILE* __wrap_fopen(const char* path, const char* mode) {
    if (std::strcmp(path, "/proc/self/status") != 0) {
        return __real_fopen(path, mode);
    }
    return *kernel.status ? fmemopen(const_cast<char*>(kernel.status), std::strlen(kernel.status), "r") : nullptr;
}

}  // extern "C"

namespace {

struct Result {
    int code;  // -1: ended by a signal
    std::string text;
};

class ProgramTest : public testing::Test {
 protected:
    void SetUp() override {
        fabric = fabric_model_new();
        no_device = nullptr;
        kernel = {};
    }
    void TearDown() override { fabric_model_free(fabric); }

    static Result run(std::vector<std::string> arguments) {
        int ends[2];
        EXPECT_EQ(pipe(ends), 0);
        const pid_t child = fork();
        if (child == 0) {
            dup2(ends[1], 1);
            dup2(ends[1], 2);
            close(ends[0]);
            arguments.insert(arguments.begin(), "milan-bus");
            std::vector<char*> text;
            for (std::string& argument : arguments) {
                text.push_back(argument.data());
            }
            text.push_back(nullptr);
            const rlimit seconds = {10, 10};  // SIGKILL: the program catches what alarm() would send
            setrlimit(RLIMIT_CPU, &seconds);
            std::exit(milan_bus_main(static_cast<int>(arguments.size()), text.data()));
        }
        close(ends[1]);
        Result result = {-1, ""};
        char part[4096];
        for (ssize_t got; (got = read(ends[0], part, sizeof part)) > 0;) {
            result.text.append(part, static_cast<size_t>(got));
        }
        close(ends[0]);
        int status = 0;
        waitpid(child, &status, 0);
        result.code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        return result;
    }
    static void expect_untouched() { EXPECT_EQ(fabric->calls, 0u) << "the fabric was touched"; }
};

TEST_F(ProgramTest, RunsOnAnImageWithoutIdentityOnlyIfTold) {
    Result told = run({"--image-without-identity", "--seconds", "2"});
    EXPECT_EQ(told.code, 0);
    EXPECT_THAT(told.text, HasSubstr("\nthe image has no identity, going on as told\n"));
    EXPECT_THAT(told.text, HasSubstr("real time: SCHED_FIFO priority 60, 1234 KiB of memory locked\n"));
    // 2 s of NOW_MS are 200 ticks of 10 ms; the last may just have woken the program
    EXPECT_THAT(told.text, ContainsRegex("\nGOOD: (199|200) centiseconds in 2000 ms, 1 attach.es., [0-9]+ passes, 200 interrupts, "
                                         "0 time-outs, rests: 0 held, 0 busy\n$"));
    EXPECT_EQ(fabric->chi[0x24 / 4], 0u) << "the interrupt is still enabled";
    EXPECT_EQ(fabric->box->tick_ctl, 0u) << "the tick still runs";

    told = run({"--image", "0123456789abcdef", "--seconds", "2"});
    EXPECT_EQ(told.code, 1);
    EXPECT_THAT(told.text, HasSubstr("\nSTOP: CHI_BUILD is 0: the image has no identity\n"));
}

// Measured on the board, 50 times: each of the two lines behind the start of the tick takes 20 ms, for HZ is 100.
TEST_F(ProgramTest, TicksAndTimeAreOfTheSameSpanOnASlowConsole) {
    kernel.line_takes_ms = 20;
    const Result told = run({"--image-without-identity", "--seconds", "1"});
    ASSERT_EQ(told.code, 0) << told.text;
    unsigned ticks = 0, ms = 0;
    ASSERT_THAT(told.text, HasSubstr("\nGOOD: "));
    ASSERT_EQ(std::sscanf(std::strstr(told.text.c_str(), "GOOD:"), "GOOD: %u centiseconds in %u ms", &ticks, &ms), 2);
    // The two lines, then the whole second, then at most the rest of a tick
    EXPECT_GE(ms, 20u + 20 + 1000);
    EXPECT_LE(ms, 20u + 20 + 1000 + 10);
    // The last tick may just have woken the program
    EXPECT_GE(ticks + 1, ms / 10);
    EXPECT_LE(ticks, ms / 10);
}

TEST_F(ProgramTest, RunsOnTheImageItIsToldOf) {
    fabric->chi[0x10 / 4] = 0x89ABCDEF;
    fabric->chi[0x14 / 4] = 0x01234567;
    EXPECT_EQ(run({"--image", "0123456789ABCDEF", "--seconds", "1"}).code, 0);
    EXPECT_THAT(run({"--image", "0123456789ABCDEE", "--seconds", "1"}).text,
                HasSubstr("STOP: CHI_BUILD is 0123456789abcdef, not 0123456789abcdee"));
    EXPECT_THAT(run({"--image-without-identity", "--seconds", "1"}).text,
                HasSubstr("STOP: CHI_BUILD is 0123456789abcdef: the image has an identity"));
}

TEST_F(ProgramTest, NeedsExactlyOneWordOnTheImage) {
    const std::vector<std::vector<std::string>> wrong = {
        {}, {"--seconds", "1"}, {"--image"}, {"--image", "0"}, {"--image", "0000000000000000"},
        {"--image", "0123456789abcde"}, {"--image", "0123456789abcdefa"}, {"--image", "0x23456789abcdef"},
        {"--image", "0123456789abcdef", "--image-without-identity"}, {"--image-without-identity", "--seconds"},
        {"--image-without-identity", "--seconds", "0"}, {"--image-without-identity", "--seconds", "-1"},
        {"--image-without-identity", "--seconds", "1x"}, {"--image-without-identity", "more"}};
    for (const auto& arguments : wrong) {
        const Result told = run(arguments);
        EXPECT_EQ(told.code, 64) << testing::PrintToString(arguments);
        EXPECT_THAT(told.text, HasSubstr("usage: milan-bus"));
    }
    expect_untouched();
}

TEST_F(ProgramTest, SaysThatThereIsNoWindow) {
    no_device = UIO_NO_WINDOW;
    const Result told = run({"--image-without-identity"});
    EXPECT_EQ(told.code, 2);
    EXPECT_EQ(told.text, "NO WINDOW: no window\n");
    expect_untouched();
}

int planted_signal;

// Every number there is, by the default actions of signal(7)
TEST_F(ProgramTest, EachSignalThatEndsItGivesTheFabricBack) {
    const std::set<int> goes_on = {SIGCHLD, SIGCONT, SIGURG, SIGWINCH, SIGTTOU};
    const std::set<int> stops_it = {SIGSTOP, SIGTTIN};
    const std::set<int> like_a_kill = {SIGKILL, SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP, SIGABRT, SIGSYS, 32, 33};
    unsigned gave_back = 0;
    for (planted_signal = 1; planted_signal <= 64; ++planted_signal) {
        SCOPED_TRACE("signal " + std::to_string(planted_signal));
        if (stops_it.contains(planted_signal)) {
            continue;
        }
        TearDown();
        SetUp();
        fabric->on_ms = [](fabric_model* f) {
            if (f->box->now_ms != 505) {
                return;
            }
            struct sigaction now = {};
            sigaction(planted_signal, nullptr, &now);
            const bool would_stop = (planted_signal == SIGTSTP || planted_signal == SIGTTOU) && now.sa_handler == SIG_DFL;
            // Not sent then: a child that stops would leave this test, and its callers, hanging
            syscall(SYS_kill, getpid(), would_stop ? SIGKILL : planted_signal);
        };
        const Result told = run({"--image-without-identity", "--seconds", "1"});
        if (like_a_kill.contains(planted_signal)) {
            EXPECT_EQ(told.code, -1);
            continue;
        }
        EXPECT_EQ(told.code, 0);
        EXPECT_THAT(told.text, goes_on.contains(planted_signal) ? HasSubstr(" centiseconds in 1000 ms")
                                                                : HasSubstr("\nGOOD: 50 centiseconds in 510 ms"));
        EXPECT_EQ(fabric->chi[0x24 / 4], 0u) << "the interrupt is still enabled";
        EXPECT_EQ(fabric->box->tick_ctl, 0u) << "the tick still runs";
        gave_back += !goes_on.contains(planted_signal);
    }
    EXPECT_EQ(gave_back, 64u - 5 - 2 - 10);
}

TEST_F(ProgramTest, AttachesAgainWhenTheDatapathWasReset) {
    fabric_model_advance(fabric, 5000);
    fabric->on_ms = [](fabric_model* f) {
        if (f->rst_epoch == 1 && f->box->now_ms == 5305) {
            fabric_model_reset_datapath(f);
        }
    };
    const Result told = run({"--image-without-identity", "--seconds", "1"});
    ASSERT_EQ(told.code, 0) << told.text;
    EXPECT_THAT(told.text, ContainsRegex("attached, RST_EPOCH 1\n.*\nRST_EPOCH has moved: the datapath was reset; attach 2\nGOOD: "));
    // 30 ticks before the reset. The wait that began at 300 ms ends by its bound
    // at 312, and up to 1000 ms there is room for 68 or 69 more.
    EXPECT_THAT(told.text, ContainsRegex("\nGOOD: 9[89] centiseconds in 100[0-9] ms, 2 attach.es., [0-9]+ passes, "
                                         "(98|99) interrupts, 1 time-outs, rests: 0 held, 0 busy\n$"));
    unsigned alive = 0, passes = 0;
    for (uint32_t i = 0; i < fabric->trace_used; ++i) {
        const trace_entry& t = fabric->trace[i];
        alive += t.call == CALL_STORE && t.block == BLOCK_CHI && t.offset == 0x2C;
    }
    ASSERT_LT(fabric->trace_used, TRACE_ENTRIES);
    ASSERT_EQ(std::sscanf(std::strstr(told.text.c_str(), "GOOD:"), "GOOD: %*u centiseconds in %*u ms, 2 attach(es), %u", &passes), 1);
    EXPECT_EQ(passes, alive);
}

// Dead for half a second: the tick goes on, and fills the ring of 16 records after 160 ms.
TEST_F(ProgramTest, SaysWhatAKilledRunLeft) {
    fabric->kill_at = 500;
    const Result killed = run({"--image-without-identity"});
    EXPECT_EQ(killed.code, -1);
    EXPECT_THAT(killed.text, HasSubstr("\ntaken out of the mailbox: 0 old event records, 0 old frames\n"));
    fabric->kill_at = 0;
    fabric_model_advance(fabric, 500);
    const Result told = run({"--image-without-identity", "--seconds", "1"});
    EXPECT_EQ(told.code, 0);
    EXPECT_THAT(told.text, HasSubstr("\ntaken out of the mailbox: 16 old event records, 0 old frames\n"));
    EXPECT_THAT(told.text, ContainsRegex("\nGOOD: (99|100) centiseconds in 1000 ms"));
}

// The datapath is reset again and again, so that no pass is ever reached.
TEST_F(ProgramTest, ASignalEndsItBetweenResets) {
    fabric->on_call = [](fabric_model* f) {
        if (f->calls > 2000) {
            f->rst_epoch = (f->rst_epoch + 1) & 0xFF;
        }
        if (f->calls == 5000) {
            syscall(SYS_kill, getpid(), SIGTERM);
        }
    };
    const Result told = run({"--image-without-identity"});
    EXPECT_EQ(told.code, 0) << told.text;
    EXPECT_THAT(told.text, HasSubstr("\nGOOD: "));
    EXPECT_LT(fabric->calls, 5500u);
    EXPECT_EQ(fabric->chi[0x24 / 4], 0u);
}

TEST_F(ProgramTest, RefusesAnotherMailbox) {
    fabric->chi[0x118 / 4] = 0x4000;
    EXPECT_THAT(run({"--image-without-identity", "--seconds", "1"}).text, HasSubstr("STOP: CHI_DIR: the block mbx"));
}

struct Refused {
    const char* name;
    void (*plant)();
    const char* says;
};
class RealTimeTest : public ProgramTest, public testing::WithParamInterface<Refused> {};

TEST_P(RealTimeTest, IsNotStartedWithout) {
    GetParam().plant();
    const Result told = run({"--image-without-identity", "--seconds", "1"});
    EXPECT_EQ(told.code, 1);
    EXPECT_THAT(told.text, HasSubstr(std::string("STOP: ") + GetParam().says));
    expect_untouched();
}

INSTANTIATE_TEST_SUITE_P(, RealTimeTest, testing::Values(
    Refused{"Timers", [] { kernel.timer_step_ns = 10000000; }, "the kernel's timers are coarser than 1 ms"},
    Refused{"Lock", [] { kernel.locks = false; }, "the memory cannot be locked: Cannot allocate memory"},
    Refused{"Priority", [] { kernel.schedules = false; }, "no real-time priority 60: Operation not permitted"},
    Refused{"KeptPolicy", [] { kernel.keeps_policy = SCHED_RR; }, "the kernel did not keep SCHED_FIFO 60"},
    Refused{"KeptPriority", [] { kernel.keeps_priority = 59; }, "the kernel did not keep SCHED_FIFO 60"},
    Refused{"NothingLocked", [] { kernel.status = "VmLck:\t       0 kB\n"; }, "the kernel says that no memory is locked"},
    Refused{"NoStatus", [] { kernel.status = ""; }, "the kernel says that no memory is locked"}),
    [](const testing::TestParamInfo<Refused>& info) { return info.param.name; });

}  // namespace
