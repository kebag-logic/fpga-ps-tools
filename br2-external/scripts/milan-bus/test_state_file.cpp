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
#include <sys/stat.h>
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
    int file = -1;

    void SetUp() override { disk::reset(); }

    std::string open(const char* name = kName) {
        const char* text = state_file_open(name, kAddress, journal, kJournal, &file);
        return text == nullptr ? std::string() : std::string(text);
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

TEST_F(StateFileTest, ACutWhileMakingLeavesNoFileOrAWholeOne) {
    testing::internal::CaptureStdout();
    const std::string initial = open();
    testing::internal::GetCapturedStdout();
    ASSERT_EQ(initial, "");

    const std::vector<disk::Call> baseline = disk::trace();
    const std::size_t making_calls = baseline.size();
    ASSERT_GT(making_calls, std::size_t{0});
    const auto renamed = std::find_if(
        baseline.begin(), baseline.end(),
        [](const disk::Call& call) { return call.op == disk::Op::Rename; });
    ASSERT_NE(renamed, baseline.end());
    const auto folder_sync = std::find_if(
        renamed + 1, baseline.end(),
        [](const disk::Call& call) { return call.op == disk::Op::Sync; });
    ASSERT_NE(folder_sync, baseline.end());
    const std::size_t making_end =
        static_cast<std::size_t>(folder_sync - baseline.begin()) + 1;

    const disk::Bytes expected = new_empty_file();
    const disk::Choice always_zero = [](std::size_t, std::size_t) -> std::size_t {
        return 0;
    };
    const disk::Choice newest = [](std::size_t, std::size_t versions) -> std::size_t {
        return versions;
    };
    const disk::Choice choices[] = {always_zero, newest};

    for (std::size_t k = 1; k <= making_calls; ++k) {
        disk::reset();
        std::size_t calls = 0;
        disk::hook = [&calls, k](const disk::Call&) {
            ++calls;
            if (calls == k) {
                disk::kill();
                return 5;
            }
            return 0;
        };

        testing::internal::CaptureStdout();
        const std::string text = open();
        testing::internal::GetCapturedStdout();
        if (k <= making_end) {
            EXPECT_FALSE(text.empty()) << "call " << k;
        }

        disk::hook = nullptr;
        const auto moment = disk::snapshot();
        for (bool names_too : {false, true}) {
            for (const disk::Choice& choice : choices) {
                disk::restore(moment);
                disk::power_cut(choice, names_too);
                disk::hook = nullptr;
                if (disk::exists(kName)) {
                    EXPECT_EQ(disk::on_disk(kName), expected);
                }
                testing::internal::CaptureStdout();
                const std::string after = open();
                testing::internal::GetCapturedStdout();
                EXPECT_EQ(after, "");
            }
        }
    }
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

        return std::vector<RefusedRow>{
            {"ShortByOneByte", short_file, {"has 659455 bytes, not 659456"}},
            {"Empty", empty_content, {"has 0 bytes, not 659456"}},
            {"LongByOne", long_file, {"has 659457 bytes, not 659456"}},
            {"ForeignHead", foreign_head, {"is not a file of saved state"}},
            {"AllZero", zero_content, {"is not a file of saved state"}},
            {"AnotherAddress", another_address, {"0x00ee0000", "0x00e40000"}},
            {"VersionTwo", version_two, {"version 2"}},
            {"HeadByte", head_byte, {"is not a file of saved state"}},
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
    const std::string text = open();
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
    int error;
    std::string text;
};

class NoAccessTest : public StateFileTest,
                     public testing::WithParamInterface<NoAccessRow> {};

const std::vector<NoAccessRow>& no_access_rows() {
    static const std::vector<NoAccessRow> rows = {
        {"OpenReadOnly", disk::Op::Open, EROFS, "does not open: Read-only file system"},
        {"OpenPermission", disk::Op::Open, EACCES, "does not open: Permission denied"},
        {"SyncIo", disk::Op::Sync, EIO, "cannot be read from its disk: Input/output error"},
        {"FlagsInvalid", disk::Op::Flags, EINVAL,
         "cannot be read from its disk: Invalid argument"},
        {"ReadIo", disk::Op::Read, EIO, "cannot be read from its disk: Input/output error"},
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
        return call.op == row.op ? row.error : 0;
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

TEST_F(StateFileTest, ReadsInTheOrderSyncThenDisk) {
    disk::put(kName, good_file());
    ASSERT_EQ(open(), "");

    const std::vector<disk::Call> calls = disk::trace();
    const auto sync = std::find_if(
        calls.begin(), calls.end(),
        [](const disk::Call& call) { return call.op == disk::Op::Sync; });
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
    }
    const auto last_flags = std::find_if(
        calls.rbegin(), calls.rend(),
        [](const disk::Call& call) { return call.op == disk::Op::Flags; });
    ASSERT_NE(last_flags, calls.rend());
    EXPECT_FALSE(last_flags->direct);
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
    ASSERT_TRUE(state_file_write(file, 512, data.data(), 256));
    EXPECT_EQ(disk::in_memory(kName), expected);
}

TEST_F(StateFileTest, WriteAndSyncTellTheReason) {
    disk::put(kName, good_file());
    ASSERT_EQ(open(), "");
    const disk::Bytes data(256, 0);

    disk::hook = [](const disk::Call& call) {
        return call.op == disk::Op::Write ? ENOSPC : 0;
    };
    const bool write_result = state_file_write(file, 0, data.data(), 256);
    const int write_error = errno;
    EXPECT_FALSE(write_result);
    EXPECT_EQ(write_error, ENOSPC);

    disk::hook = [](const disk::Call& call) {
        return call.op == disk::Op::Sync ? EIO : 0;
    };
    const bool sync_result = state_file_sync(file);
    const int sync_error = errno;
    disk::hook = nullptr;
    EXPECT_FALSE(sync_result);
    EXPECT_EQ(sync_error, EIO);
}

// The same calls on this PC's own file system.
TEST_F(StateFileTest, RealFiles) {
    std::string folder = testing::TempDir() + "/state-file-XXXXXX";
    ASSERT_NE(mkdtemp(folder.data()), nullptr);
    const std::string state = folder + "/state", fifo = folder + "/fifo";

    testing::internal::CaptureStdout();
    ASSERT_EQ(open(state.c_str()), "");
    close(file);
    EXPECT_EQ(std::filesystem::file_size(state), kFileBytes);
    ASSERT_EQ(open(state.c_str()), "");
    EXPECT_TRUE(state_file_write(file, 0, std::vector<std::uint8_t>(256, 0x5a).data(), 256));
    EXPECT_TRUE(state_file_sync(file));
    close(file);
    ASSERT_EQ(open(state.c_str()), "");
    close(file);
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
