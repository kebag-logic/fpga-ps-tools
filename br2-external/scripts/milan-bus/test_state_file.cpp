// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
//
// test_state_file.cpp: the file by itself: made, read from the disk, or refused by
// name. The numbers and the first line are written out here, not taken from the code.

#include <gtest/gtest.h>
#include <gmock/gmock.h>

extern "C" {
#include "state_file.h"
#include "report.h"
}

#include "state_disk.h"

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <string>
#include <linux/magic.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/types.h>
#include <unistd.h>
#include <vector>

namespace {

constexpr std::uint32_t kAddress = 0x00e40000;
constexpr std::uint32_t kJournal = 655360;
constexpr std::size_t kHead = 4096;
constexpr std::size_t kFileBytes = 659456;
constexpr char kName[] = "/disk/state";
constexpr char kHeadLine[] =
    "milan saved state, version 1, journal at 0x00e40000, 655360 bytes\n";

disk::Bytes good_file() {
    disk::Bytes content(kFileBytes, 0);
    std::copy_n(kHeadLine, sizeof(kHeadLine) - 1, content.begin());
    for (std::size_t i = 0; i < kJournal; ++i) {
        content[kHead + i] = static_cast<std::uint8_t>((i * 7 + i / 256) & 0xff);
    }
    return content;
}

disk::Bytes new_empty_file() {
    disk::Bytes content(kFileBytes, 0);
    std::copy_n(kHeadLine, sizeof(kHeadLine) - 1, content.begin());
    std::fill(content.begin() + kHead, content.end(), 0xff);
    return content;
}

class StateFileTest : public testing::Test {
  protected:
    alignas(4096) static std::uint8_t journal[655360];
    state_file file{};

    void SetUp() override { disk::reset(); }

    std::string open(const char* name = kName) {
        const char* text = state_file_open(name, kAddress, journal, kJournal, &file);
        return text == nullptr ? std::string() : std::string(text);
    }
    std::string quiet_open() {
        testing::internal::CaptureStdout();
        const std::string text = open();
        testing::internal::GetCapturedStdout();
        return text;
    }
};

alignas(4096) std::uint8_t StateFileTest::journal[655360];

TEST_F(StateFileTest, AGoodFileIsReadWhole) {
    const disk::Bytes content = good_file();
    disk::put(kName, content);

    testing::internal::CaptureStdout();
    const std::string text = open();
    const std::string log = testing::internal::GetCapturedStdout();

    EXPECT_EQ(text, "");
    EXPECT_EQ(log, "");
    const disk::Bytes expected(content.begin() + kHead, content.end());
    const disk::Bytes actual(std::begin(journal), std::end(journal));
    EXPECT_EQ(actual, expected);
    EXPECT_EQ(disk::on_disk(kName), content);
}

TEST_F(StateFileTest, AMissingFileIsMadeAndNamed) {
    testing::internal::CaptureStdout();
    const std::string text = open();
    const std::string log = testing::internal::GetCapturedStdout();

    EXPECT_EQ(text, "");
    EXPECT_EQ(log, "saved state: there was no /disk/state, made a new, empty one\n");
    const disk::Bytes made = disk::on_disk(kName);
    ASSERT_EQ(made.size(), kFileBytes);
    EXPECT_EQ(made, new_empty_file());
    EXPECT_FALSE(disk::exists("/disk/state.new"));
    EXPECT_TRUE(std::all_of(std::begin(journal), std::end(journal),
                            [](std::uint8_t byte) { return byte == 0xff; }));
}

// Before each call of a first start, and once behind its end.
TEST_F(StateFileTest, ACutWhileMakingLeavesNoFileOrAWholeOne) {
    ASSERT_EQ(quiet_open(), "");
    const std::size_t calls_of_a_start = disk::trace().size();
    const disk::Bytes expected = new_empty_file();
    const disk::Choice nothing = [](std::size_t, std::size_t) { return std::size_t{0}; };
    const disk::Choice newest = [](std::size_t, std::size_t versions) { return versions; };

    for (std::size_t k = 1; k <= calls_of_a_start + 1; ++k) {
        disk::reset();
        std::size_t calls = 0;
        disk::hook = [&calls, k](const disk::Call&) {
            if (++calls == k) disk::kill();
            return 0;
        };
        const bool started = quiet_open().empty();
        EXPECT_EQ(started, k > calls_of_a_start) << "call " << k;
        disk::hook = nullptr;
        disk::restart();
        const auto moment = disk::snapshot();
        for (const bool names_too : {false, true}) {
            for (const disk::Choice& choice : {nothing, newest}) {
                disk::restore(moment);
                disk::power_cut(choice, names_too);
                EXPECT_TRUE(!started || disk::exists(kName)) << "a start has ended, and the file has lost its name";
                if (disk::exists(kName)) {
                    EXPECT_EQ(disk::on_disk(kName), expected) << "call " << k;
                }
                EXPECT_EQ(quiet_open(), "") << "call " << k;
            }
        }
        // The program dies, Linux does not; the next start ends, and then the power fails
        disk::restore(moment);
        EXPECT_EQ(quiet_open(), "") << "call " << k;
        disk::power_cut(nothing, false);
        ASSERT_TRUE(disk::exists(kName)) << "killed at call " << k << ", and the next start left the name in memory";
        EXPECT_EQ(disk::on_disk(kName), expected) << "call " << k;
    }
}

// What an earlier start has left, longer than the file.
TEST_F(StateFileTest, AnOldHalfFileIsEmptiedFirst) {
    disk::put("/disk/state.new", disk::Bytes(kFileBytes + 4096, 0x5a));
    testing::internal::CaptureStdout();
    EXPECT_EQ(open(), "");
    testing::internal::GetCapturedStdout();
    EXPECT_EQ(disk::on_disk(kName), new_empty_file());
    EXPECT_FALSE(disk::exists("/disk/state.new"));
}

// The folder's sync fails: the file has its name, and a cut could still take it.
TEST_F(StateFileTest, ANameThatMayBeLostIsRefused) {
    disk::hook = [](const disk::Call& call) { return call.op == disk::Op::Sync && call.name == "/disk" ? EIO : 0; };
    testing::internal::CaptureStdout();
    const std::string text = open();
    EXPECT_EQ(testing::internal::GetCapturedStdout(), "saved state: there was no /disk/state, made a new, empty one\n");
    EXPECT_EQ(text, "saved state: the name /disk/state cannot be brought to its disk: Input/output error");
}

TEST_F(StateFileTest, AFullDiskLeavesNothingUnderTheName) {
    std::size_t writes = 0;
    disk::hook = [&writes](const disk::Call& call) {
        if (call.op != disk::Op::Write) {
            return 0;
        }
        ++writes;
        return writes >= 10 ? ENOSPC : 0;
    };

    const std::string text = open();
    disk::hook = nullptr;
    EXPECT_THAT(text, testing::HasSubstr("cannot be made: No space left on device"));
    EXPECT_FALSE(disk::exists(kName));
    EXPECT_FALSE(disk::exists("/disk/state.new"));
}

TEST_F(StateFileTest, NoFolder) {
    EXPECT_THAT(open("/disk/none/state"),
                testing::HasSubstr("cannot be made: No such file or directory"));
}

struct RefusedRow {
    std::string name;
    disk::Bytes content;
    std::vector<std::string> text;
};

class RefusedFileTest : public StateFileTest,
                        public testing::WithParamInterface<RefusedRow> {};

const std::vector<RefusedRow>& refused_rows() {
    static const std::vector<RefusedRow> rows = [] {
        const disk::Bytes original = good_file();
        disk::Bytes short_file = original;
        short_file.pop_back();
        const disk::Bytes empty_content;
        disk::Bytes long_file = original;
        long_file.push_back(0);
        disk::Bytes foreign_head = original;
        foreign_head[0] = 0;
        const disk::Bytes zero_content(kFileBytes, 0);
        disk::Bytes another_address = original;
        const std::string address_head =
            "milan saved state, version 1, journal at 0x00ee0000, 655360 bytes\n";
        std::copy(address_head.begin(), address_head.end(), another_address.begin());
        disk::Bytes version_two = original;
        const std::string version_head =
            "milan saved state, version 2, journal at 0x00e40000, 655360 bytes\n";
        std::copy(version_head.begin(), version_head.end(), version_two.begin());
        disk::Bytes head_byte = original;
        head_byte[kHead - 1] = 1;
        const disk::Bytes only_ff(kFileBytes, 0xff), only_letters(kFileBytes, 'x');

        return std::vector<RefusedRow>{
            {"ShortByOneByte", short_file, {"has 659455 bytes, not 659456"}},
            {"Empty", empty_content, {"has 0 bytes, not 659456"}},
            {"LongByOne", long_file, {"has 659457 bytes, not 659456"}},
            {"ForeignHead", foreign_head, {"is not a file of saved state"}},
            {"AllZero", zero_content, {"is not a file of saved state"}},
            {"AnotherAddress", another_address, {"0x00ee0000", "0x00e40000"}},
            {"VersionTwo", version_two, {"version 2"}},
            {"HeadByte", head_byte, {"is not a file of saved state"}},
            {"OnlyFf", only_ff, {"is not a file of saved state"}},
            {"OnlyLetters", only_letters, {"is not a file of saved state"}},
        };
    }();
    return rows;
}

std::string refused_row_name(const testing::TestParamInfo<RefusedRow>& info) {
    return info.param.name;
}

TEST_P(RefusedFileTest, Refusal) {
    const RefusedRow& row = GetParam();
    disk::put(kName, row.content);
    std::fill(std::begin(journal), std::end(journal), 'x');
    journal[5000] = '\n';  // a search for the line's end that leaves the first page would stop here
    const std::string text = open();
    EXPECT_EQ(journal[5000], '\n');
    ASSERT_FALSE(text.empty());
    for (const std::string& wanted : row.text) {
        EXPECT_THAT(text, testing::HasSubstr(wanted));
    }
    EXPECT_EQ(disk::on_disk(kName), row.content);
    for (const disk::Call& call : disk::trace()) {
        EXPECT_NE(call.op, disk::Op::Write);
        EXPECT_NE(call.op, disk::Op::Rename);
        EXPECT_NE(call.op, disk::Op::Unlink);
    }
}

INSTANTIATE_TEST_SUITE_P(Rows, RefusedFileTest, testing::ValuesIn(refused_rows()),
                         refused_row_name);

struct NoAccessRow {
    std::string name;
    disk::Op op;
    bool direct;
    int error;
    std::string text;
};

class NoAccessTest : public StateFileTest,
                     public testing::WithParamInterface<NoAccessRow> {};

const std::vector<NoAccessRow>& no_access_rows() {
    static const std::vector<NoAccessRow> rows = {
        {"OpenReadOnly", disk::Op::Open, false, EROFS, "does not open: Read-only file system"},
        {"OpenPermission", disk::Op::Open, false, EACCES, "does not open: Permission denied"},
        {"SyncIo", disk::Op::Sync, false, EIO, "cannot be read from its disk: Input/output error"},
        {"NoDirect", disk::Op::Open, true, EINVAL,
         "cannot be read from its disk: Invalid argument"},
        {"ReadIo", disk::Op::Read, true, EIO, "cannot be read from its disk: Input/output error"},
    };
    return rows;
}

std::string no_access_row_name(const testing::TestParamInfo<NoAccessRow>& info) {
    return info.param.name;
}

TEST_P(NoAccessTest, Refusal) {
    const NoAccessRow& row = GetParam();
    const disk::Bytes content = good_file();
    disk::put(kName, content);
    disk::hook = [&row](const disk::Call& call) {
        return call.op == row.op && call.direct == row.direct && call.name == kName ? row.error : 0;
    };
    const std::string text = open();
    disk::hook = nullptr;

    ASSERT_FALSE(text.empty());
    EXPECT_THAT(text, testing::HasSubstr(row.text));
    EXPECT_EQ(disk::on_disk(kName), content);
    for (const disk::Call& call : disk::trace()) {
        EXPECT_NE(call.op, disk::Op::Write);
    }
}

INSTANTIATE_TEST_SUITE_P(Rows, NoAccessTest, testing::ValuesIn(no_access_rows()),
                         no_access_row_name);

// ext4 with data=journal, and tmpfs: O_DIRECT is taken, and the read comes from memory.
TEST_F(StateFileTest, AFileSystemThatReadsMemoryIsRefused) {
    for (const disk::Direct direct : {disk::Direct::MemoryAndSaysSo, disk::Direct::MemoryAndSaysNothing}) {
        disk::reset();
        disk::put(kName, good_file());
        disk::direct = direct;
        EXPECT_EQ(open(), "saved state: the file system of /disk/state does not say that it reads the disk and not Linux's memory");
        for (const disk::Call& call : disk::trace()) EXPECT_NE(call.op, disk::Op::Read);
    }
}

TEST_F(StateFileTest, ReadsInTheOrderSyncThenDisk) {
    disk::put(kName, good_file());
    ASSERT_EQ(open(), "");

    const disk::Bytes data(256, 0);
    ASSERT_TRUE(state_file_write(&file, 0, data.data(), 256));

    const std::vector<disk::Call> calls = disk::trace();
    const auto sync = std::find_if(
        calls.begin(), calls.end(),
        [](const disk::Call& call) { return call.op == disk::Op::Sync && call.name == kName; });
    const auto read = std::find_if(
        calls.begin(), calls.end(),
        [](const disk::Call& call) { return call.op == disk::Op::Read; });
    ASSERT_NE(sync, calls.end());
    ASSERT_NE(read, calls.end());
    EXPECT_LT(sync - calls.begin(), read - calls.begin());
    for (const disk::Call& call : calls) {
        if (call.op == disk::Op::Read) {
            EXPECT_TRUE(call.direct);
        }
        if (call.op == disk::Op::Write) {
            EXPECT_FALSE(call.direct);
        }
    }
}

TEST_F(StateFileTest, WriteGoesOnAfterAShortOne) {
    disk::put(kName, good_file());
    ASSERT_EQ(open(), "");

    disk::Bytes data(256);
    for (std::size_t i = 0; i < data.size(); ++i) {
        data[i] = static_cast<std::uint8_t>(i);
    }
    disk::Bytes expected = disk::in_memory(kName);
    std::copy(data.begin(), data.end(), expected.begin() + kHead + 512);
    disk::write_most = 100;
    ASSERT_TRUE(state_file_write(&file, 512, data.data(), 256));
    EXPECT_EQ(disk::in_memory(kName), expected);
}

TEST_F(StateFileTest, WriteAndSyncTellTheReason) {
    disk::put(kName, good_file());
    ASSERT_EQ(open(), "");
    const disk::Bytes data(256, 0);

    disk::hook = [](const disk::Call& call) {
        return call.op == disk::Op::Write ? ENOSPC : 0;
    };
    const bool write_result = state_file_write(&file, 0, data.data(), 256);
    const int write_error = errno;
    EXPECT_FALSE(write_result);
    EXPECT_EQ(write_error, ENOSPC);

    disk::hook = [](const disk::Call& call) {
        return call.op == disk::Op::Sync ? EIO : 0;
    };
    const bool sync_result = state_file_sync(&file);
    const int sync_error = errno;
    disk::hook = nullptr;
    EXPECT_FALSE(sync_result);
    EXPECT_EQ(sync_error, EIO);
}

// The same calls on this PC's own file system. Linux's own tmpfs is refused.
TEST_F(StateFileTest, RealFiles) {
    std::string folder = testing::TempDir() + "/state-file-XXXXXX";
    ASSERT_NE(mkdtemp(folder.data()), nullptr);
    const std::string state = folder + "/state", fifo = folder + "/fifo";

    struct statfs here;
    ASSERT_EQ(statfs(folder.c_str(), &here), 0);
    testing::internal::CaptureStdout();
    if (here.f_type == TMPFS_MAGIC) {
        EXPECT_THAT(open(state.c_str()), testing::HasSubstr("does not say that it reads the disk"));
        testing::internal::GetCapturedStdout();
        std::filesystem::remove_all(folder);
        return;
    }
    ASSERT_EQ(open(state.c_str()), "");
    state_file_close(&file);
    EXPECT_EQ(std::filesystem::file_size(state), kFileBytes);
    ASSERT_EQ(open(state.c_str()), "");
    EXPECT_TRUE(state_file_write(&file, 0, std::vector<std::uint8_t>(256, 0x5a).data(), 256));
    EXPECT_TRUE(state_file_sync(&file));
    state_file_close(&file);
    ASSERT_EQ(open(state.c_str()), "");
    state_file_close(&file);
    testing::internal::GetCapturedStdout();
    EXPECT_EQ(journal[255], 0x5a);
    EXPECT_EQ(journal[256], 0xff);

    EXPECT_THAT(open(folder.c_str()), testing::HasSubstr("does not open: Is a directory"));
    ASSERT_EQ(mkfifo(fifo.c_str(), 0600), 0);
    EXPECT_THAT(open(fifo.c_str()), testing::HasSubstr("is not a plain file"));
    ASSERT_EQ(chmod(state.c_str(), 0400), 0);
    if (geteuid() != 0) {
        EXPECT_THAT(open(state.c_str()), testing::HasSubstr("does not open: Permission denied"));
    }
    std::filesystem::remove_all(folder);
}

}  // namespace
