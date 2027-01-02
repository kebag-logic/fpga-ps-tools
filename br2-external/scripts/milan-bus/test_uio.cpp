// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
//
// test_uio.cpp: uio.c on a planted sysfs, with a socket in place of /dev/uio0.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdarg>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/time.h>
#include <unistd.h>

extern "C" {
#include "port.h"
#include "uio.h"
}

namespace {

std::string root;
bool plain_file = false;
bool locked = false;
int fail_map = -1;
int uio_fd = -1;
int kernel_end = -1;  // what Linux would hold of /dev/uio0

struct MapCall {
    std::size_t size;
    int prot;
    int flags;
    off_t offset;
};

std::vector<MapCall> mmaps;
alignas(65536) static unsigned char mapping_buffers[3][65536];

std::string redirected(const std::string &path)
{
    if (path.starts_with("/sys/") || path.starts_with("/dev/uio0"))
        return root + path;
    return path;
}

}  // namespace

extern "C" {
int __real_open(const char *, int, ...);
int __real_access(const char *, int);
int __real_fstat(int, struct stat *);
int __real_flock(int, int);
void *__real_mmap(void *, size_t, int, int, int, off_t);
}

extern "C" int __wrap_open(const char *path, int flags, ...)
{
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list args;
        va_start(args, flags);
        mode = static_cast<mode_t>(va_arg(args, int));
        va_end(args);
    }
    const std::string original(path);
    const bool is_device = original.starts_with("/dev/uio0");
    const std::string actual = redirected(original);
    if (!is_device)
        return __real_open(actual.c_str(), flags, mode);
    int ends[2];
    if (__real_access(actual.c_str(), F_OK) || (flags & O_ACCMODE) != O_RDWR || socketpair(AF_UNIX, SOCK_SEQPACKET, 0, ends))
        return -1;
    uio_fd = ends[0];
    kernel_end = ends[1];
    return uio_fd;
}

extern "C" int __wrap_access(const char *path, int mode)
{
    return __real_access(redirected(std::string(path)).c_str(), mode);
}

extern "C" int __wrap_fstat(int fd, struct stat *status)
{
    const int result = __real_fstat(fd, status);
    status->st_mode = (plain_file ? S_IFREG : S_IFCHR) | 0600;
    status->st_rdev = makedev(240, 0);
    return result;
}

extern "C" int __wrap_flock(int, int how)
{
    EXPECT_EQ(how, LOCK_EX | LOCK_NB) << "another program could share it, or this one would wait for it";
    if (locked) {
        errno = EWOULDBLOCK;
        return -1;
    }
    return 0;
}

extern "C" void *__wrap_mmap(void *address, size_t size, int prot, int flags,
                             int fd, off_t offset)
{
    if (uio_fd < 0 || fd != uio_fd)
        return __real_mmap(address, size, prot, flags, fd, offset);

    mmaps.push_back({size, prot, flags, offset});
    const off_t page = offset / 4096;
    if (fail_map >= 0 && page == static_cast<off_t>(fail_map)) {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    if (page < 0 || static_cast<std::size_t>(page) >= 3) {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    return mapping_buffers[static_cast<std::size_t>(page)];
}

namespace {

struct RefusalCase {
    const char *name;
    const char *path;
    std::string bytes;
    bool remove;
    const char *says;
};

const RefusalCase refusal_cases[] = {
    {"NameWrong", "name", "other\n", false, "uio0 is 'other'"},
    {"StatusDisabled", "device/of_node/status", "disabled", false, "not 'okay'"},
    {"StatusRemoved", "device/of_node/status", "", true, "not 'okay'"},
    {"Map0FolderRemoved", "maps/map0", "", true, "map0 is missing"},
    {"Map0NameWrong", "maps/map0/name", "xxx\n", false, "map0 has the name 'xxx'"},
    {"Map0NameEmpty", "maps/map0/name", "", false, "map0 is missing"},
    {"Map0AddrWrong", "maps/map0/addr", "0x80000000\n", false, "maps/map0/addr is '0x80000000'"},
    {"Map0SizeWrong", "maps/map0/size", "0x2000\n", false, "maps/map0/size is '0x2000'"},
    {"Map0OffsetWrong", "maps/map0/offset", "0x10\n", false, "maps/map0/offset is '0x10'"},
    {"Map0AddrEmpty", "maps/map0/addr", "", false, "maps/map0/addr is missing or empty"},
    {"Map0AddrInvalid", "maps/map0/addr", "0x9000000z\n", false, "maps/map0/addr is"},
    {"Map0SizeRemoved", "maps/map0/size", "", true, "maps/map0/size is missing or empty"},
    {"Map1FolderRemoved", "maps/map1", "", true, "map1 is missing"},
    {"Map1NameWrong", "maps/map1/name", "xxx\n", false, "map1 has the name 'xxx'"},
    {"Map1NameEmpty", "maps/map1/name", "", false, "map1 is missing"},
    {"Map1AddrWrong", "maps/map1/addr", "0x80000000\n", false, "maps/map1/addr is '0x80000000'"},
    {"Map1SizeWrong", "maps/map1/size", "0x2000\n", false, "maps/map1/size is '0x2000'"},
    {"Map1OffsetWrong", "maps/map1/offset", "0x10\n", false, "maps/map1/offset is '0x10'"},
    {"Map1AddrEmpty", "maps/map1/addr", "", false, "maps/map1/addr is missing or empty"},
    {"Map1AddrInvalid", "maps/map1/addr", "0x9000000z\n", false, "maps/map1/addr is"},
    {"Map1SizeRemoved", "maps/map1/size", "", true, "maps/map1/size is missing or empty"},
    {"Map2FolderRemoved", "maps/map2", "", true, "map2 is missing"},
    {"Map2NameWrong", "maps/map2/name", "xxx\n", false, "map2 has the name 'xxx'"},
    {"Map2NameEmpty", "maps/map2/name", "", false, "map2 is missing"},
    {"Map2AddrWrong", "maps/map2/addr", "0x80000000\n", false, "maps/map2/addr is '0x80000000'"},
    {"Map2SizeWrong", "maps/map2/size", "0x2000\n", false, "maps/map2/size is '0x2000'"},
    {"Map2OffsetWrong", "maps/map2/offset", "0x10\n", false, "maps/map2/offset is '0x10'"},
    {"Map2AddrEmpty", "maps/map2/addr", "", false, "maps/map2/addr is missing or empty"},
    {"Map2AddrInvalid", "maps/map2/addr", "0x9000000z\n", false, "maps/map2/addr is"},
    {"Map2SizeRemoved", "maps/map2/size", "", true, "maps/map2/size is missing or empty"},
    {"FourthMap", "maps/map3/name", "x\n", false, "more than 3 maps"},
    {"CrcRemoved", "device/of_node/fabric-crc32", "", true, "no record of a loaded fabric (fabric-crc32)"},
    {"SizeRemoved", "device/of_node/fabric-size", "", true, "(fabric-size)"},
    {"CrcShort", "device/of_node/fabric-crc32", std::string("\xa8\x74\xe1", 3), false, "(fabric-crc32)"},
    {"CrcLong", "device/of_node/fabric-crc32", std::string("\xa8\x74\xe1\x11\x22", 5), false, "(fabric-crc32)"},
    {"SizeZero", "device/of_node/fabric-size", std::string("\0\0\0\0", 4), false, "says 0 bytes"},
    {"DevWrong", "dev", "240:1\n", false, "is not the device 240:1"},
    {"DevRemoved", "dev", "", true, "no device number"},
};

class UioTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        const auto *test = ::testing::UnitTest::GetInstance()->current_test_info();
        std::string test_name = test->name();
        std::replace(test_name.begin(), test_name.end(), '/', '_');
        folder = std::filesystem::path(::testing::TempDir()) /
                 (test_name + "-" + std::to_string(::getpid()));
        std::filesystem::remove_all(folder);
        std::filesystem::create_directories(folder);
        root = folder.string();
        plain_file = false;
        locked = false;
        fail_map = -1;
        uio_fd = -1;
        mmaps.clear();

        std::filesystem::create_directories(folder / "dev");
        std::ofstream device(folder / "dev/uio0", std::ios::binary);
        device.close();

        put("name", "milan-chi\n");
        put("dev", "240:0\n");
        put("device/of_node/status", std::string("okay\0", 5));
        put("device/of_node/fabric-crc32", std::string("\xa8\x74\xe1\x11", 4));
        put("device/of_node/fabric-size", std::string("\0\x3d\x9c\x48", 4));
        put("maps/map0/name", "csr\n");
        put("maps/map0/addr", "0x90000000\n");
        put("maps/map0/size", "0x10000\n");
        put("maps/map0/offset", "0x0\n");
        put("maps/map1/name", "mbx\n");
        put("maps/map1/addr", "0x90100000\n");
        put("maps/map1/size", "0x8000\n");
        put("maps/map1/offset", "0x0\n");
        put("maps/map2/name", "chi\n");
        put("maps/map2/addr", "0x90120000\n");
        put("maps/map2/size", "0x1000\n");
        put("maps/map2/offset", "0x0\n");
    }

    void TearDown() override
    {
        std::filesystem::remove_all(folder);
        close(uio_fd);
        close(kernel_end);
    }

    void put(const std::string &relative, std::string bytes)
    {
        const auto path = uio0_path() / relative;
        std::filesystem::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }

    void drop(const std::string &relative)
    {
        std::filesystem::remove_all(uio0_path() / relative);
    }

    std::filesystem::path folder;

private:
    std::filesystem::path uio0_path() const
    {
        return folder / "sys/class/uio/uio0";
    }
};

TEST_F(UioTest, AcceptsTheGoodTree)
{
    const struct port *port = nullptr;
    EXPECT_EQ(uio_open(&port), nullptr);
    ASSERT_NE(port, nullptr);
    ASSERT_EQ(mmaps.size(), 3u);

    constexpr std::size_t sizes[] = {0x10000, 0x8000, 0x1000};
    constexpr off_t offsets[] = {0, 4096, 8192};
    for (std::size_t i = 0; i < mmaps.size(); ++i) {
        EXPECT_EQ(mmaps[i].size, sizes[i]);
        EXPECT_EQ(mmaps[i].offset, offsets[i]);
        EXPECT_EQ(mmaps[i].prot, PROT_READ | PROT_WRITE);
        EXPECT_EQ(mmaps[i].flags, MAP_SHARED);
    }
}

class UioRefusalTest : public UioTest,
                       public ::testing::WithParamInterface<RefusalCase> {};

TEST_P(UioRefusalTest, RefusesByName)
{
    const auto &row = GetParam();
    if (row.remove)
        drop(row.path);
    else
        put(row.path, row.bytes);

    const struct port *port = nullptr;
    const char *why = uio_open(&port);
    ASSERT_NE(why, nullptr);
    EXPECT_THAT(why, ::testing::HasSubstr(row.says));
    EXPECT_EQ(port, nullptr);
    EXPECT_TRUE(mmaps.empty());
}

INSTANTIATE_TEST_SUITE_P(
    Refusals, UioRefusalTest, ::testing::ValuesIn(refusal_cases),
    [](const ::testing::TestParamInfo<RefusalCase> &info) {
        return std::string(info.param.name);
    });

TEST_F(UioTest, NoWindow)
{
    drop("");
    const struct port *port = nullptr;
    const char *expected = UIO_NO_WINDOW;
    EXPECT_EQ(uio_open(&port), expected);
}

TEST_F(UioTest, RefusesAPlainFile)
{
    plain_file = true;
    const struct port *port = nullptr;
    const char *why = uio_open(&port);
    ASSERT_NE(why, nullptr);
    EXPECT_THAT(why, ::testing::HasSubstr("is not the device"));
}

TEST_F(UioTest, RefusesASecondProgram)
{
    locked = true;
    const struct port *port = nullptr;
    const char *why = uio_open(&port);
    ASSERT_NE(why, nullptr);
    EXPECT_THAT(why, ::testing::HasSubstr("another program uses"));
}

class UioMapFailureTest : public UioTest,
                          public ::testing::WithParamInterface<int> {};

TEST_P(UioMapFailureTest, RefusesAFailedMap)
{
    fail_map = GetParam();
    const struct port *port = nullptr;
    const char *why = uio_open(&port);
    ASSERT_NE(why, nullptr);
    const std::string says = "map" + std::to_string(fail_map) + " cannot be mapped";
    EXPECT_THAT(why, ::testing::HasSubstr(says));
}

INSTANTIATE_TEST_SUITE_P(MapFailures, UioMapFailureTest,
                         ::testing::Values(0, 1, 2));

class UioInterruptTest : public UioTest {
protected:
    void SetUp() override
    {
        UioTest::SetUp();
        ASSERT_EQ(uio_open(&port), nullptr);
    }
    static void interrupt(int32_t count) { ASSERT_EQ(write(kernel_end, &count, 4), 4); }
    // Milliseconds that the wait took
    long wait(unsigned most_ms, enum irq_wait expected)
    {
        const auto began = std::chrono::steady_clock::now();
        EXPECT_EQ(port->wait_irq(most_ms), expected);
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
    }
    const struct port *port = nullptr;
};

TEST_F(UioInterruptTest, ArmWritesA32BitOne)
{
    unsigned char got[8] = {};
    const int32_t one = 1;
    EXPECT_TRUE(port->arm());
    ASSERT_EQ(recv(kernel_end, got, sizeof got, MSG_DONTWAIT), 4);
    EXPECT_EQ(std::memcmp(got, &one, 4), 0);
}

TEST_F(UioInterruptTest, EachInterruptEndsOneWait)
{
    interrupt(7);
    EXPECT_LT(wait(1000, IRQ_CAME), 500);
    EXPECT_GE(wait(30, IRQ_TIMEOUT), 30);
    interrupt(8);
    wait(1000, IRQ_CAME);
}

TEST_F(UioInterruptTest, ASignalEndsTheWaitEarly)
{
    struct sigaction nothing = {};
    nothing.sa_handler = [](int) {};
    sigaction(SIGALRM, &nothing, nullptr);
    const itimerval soon = {{0, 0}, {0, 20000}};
    setitimer(ITIMER_REAL, &soon, nullptr);
    EXPECT_LT(wait(5000, IRQ_SIGNAL), 1000);
}

// Against the C++ library's clock, which is CLOCK_MONOTONIC on Linux
TEST_F(UioInterruptTest, TheClockAndTheSleepAreLinuxs)
{
    using namespace std::chrono;
    const auto now = [] { return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count(); };
    for (const unsigned us : {500u, 1100000u}) {  // below and above a second
        const int64_t before = now();
        const int64_t began = static_cast<int64_t>(port->clock_us());
        port->sleep_us(us);
        const int64_t ended = static_cast<int64_t>(port->clock_us());
        EXPECT_GE(began, before);
        EXPECT_LE(ended, now());
        EXPECT_GE(ended - began, us);
        EXPECT_LT(ended - began, us + 400000);
    }
}

TEST_F(UioInterruptTest, ADeviceThatIsGoneIsNamed)
{
    signal(SIGPIPE, SIG_IGN);
    close(kernel_end);
    wait(1000, IRQ_BROKEN);
    EXPECT_FALSE(port->arm());
}

TEST_F(UioInterruptTest, EachBlockIsItsOwnMap)
{
    port->store(BLOCK_CSR, 0x720, 0x11111111);
    port->store(BLOCK_MBX, 0x7ffc, 0x22222222);
    port->store(BLOCK_CHI, 0x02c, 0x33333333);
    EXPECT_EQ(*reinterpret_cast<uint32_t *>(mapping_buffers[0] + 0x720), 0x11111111u);
    EXPECT_EQ(*reinterpret_cast<uint32_t *>(mapping_buffers[1] + 0x7ffc), 0x22222222u);
    EXPECT_EQ(*reinterpret_cast<uint32_t *>(mapping_buffers[2] + 0x02c), 0x33333333u);
    EXPECT_EQ(port->load(BLOCK_CHI, 0x02c), 0x33333333u);
}

}  // namespace
