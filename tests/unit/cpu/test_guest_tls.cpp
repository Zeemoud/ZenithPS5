// SPDX-License-Identifier: GPL-2.0-only
#include "cpu/guest_tls.hpp"

#include <cstring>
#include <gtest/gtest.h>
#include <utility>
#include <vector>

using namespace zenith;

namespace {

constexpr GuestAddr tlsBase = 0x2000'0000'0000ULL;
constexpr GuestAddr imageBase = 0x2000'0010'0000ULL;

template <class T> T readGuest(GuestAddr address) {
    T value{};
    std::memcpy(&value, memory::AddressSpace::hostPointer(address), sizeof(value));
    return value;
}

} // namespace

class GuestTlsTest : public ::testing::Test {
protected:
    // Maps `bytes` as the initialized thread-local data of the program.
    void mapImage(const std::vector<u8>& bytes) {
        ASSERT_TRUE(space.map(imageBase, memory::guestPageSize, platform::readWrite, "image"));
        std::memcpy(memory::AddressSpace::hostPointer(imageBase), bytes.data(), bytes.size());
    }

    memory::AddressSpace space;
};

TEST_F(GuestTlsTest, WithoutThreadLocalDataItIsJustAThreadControlBlock) {
    const auto tls = cpu::GuestTls::create(space, tlsBase);

    ASSERT_TRUE(tls.ok()) << tls.error();
    const GuestAddr pointer = tls.value().threadPointer();
    EXPECT_EQ(readGuest<u64>(pointer + cpu::GuestTls::selfOffset), pointer);
    EXPECT_EQ(readGuest<u64>(pointer + cpu::GuestTls::selfOffset2), pointer);
    EXPECT_EQ(readGuest<u64>(pointer + cpu::GuestTls::dtvOffset), 0U);
    EXPECT_EQ(readGuest<u64>(pointer + cpu::GuestTls::stackGuardOffset), cpu::GuestTls::stackGuardValue);
    EXPECT_EQ(pointer % 64, 0U);
}

TEST_F(GuestTlsTest, CopiesTheInitializedDataAndZeroesTheRest) {
    mapImage({1, 2, 3, 4, 5, 6, 7, 8});

    const auto tls = cpu::GuestTls::create(space, tlsBase, {imageBase, 8, 24, 8});

    ASSERT_TRUE(tls.ok()) << tls.error();
    // The variables end at the thread pointer (rounded up to the alignment of the segment): 24 bytes below it.
    EXPECT_EQ(tls.value().variablesStart(), tls.value().threadPointer() - 24);
    EXPECT_EQ(readGuest<u64>(tls.value().variablesStart()), 0x0807060504030201ULL);
    EXPECT_EQ(readGuest<u64>(tls.value().variablesStart() + 8), 0U);
    EXPECT_EQ(readGuest<u64>(tls.value().variablesStart() + 16), 0U);
}

TEST_F(GuestTlsTest, KeepsTheDistanceTheLinkerComputesForAnAlignedSegment) {
    mapImage({9});

    // 100 bytes aligned to 64: the linker puts the segment at -alignUp(100, 64) = -128 from the thread pointer.
    const auto tls = cpu::GuestTls::create(space, tlsBase, {imageBase, 1, 100, 64});

    ASSERT_TRUE(tls.ok()) << tls.error();
    EXPECT_EQ(tls.value().threadPointer() - tls.value().variablesStart(), 128U);
    EXPECT_EQ(tls.value().variablesStart() % 64, 0U);
    EXPECT_EQ(tls.value().threadPointer() % 64, 0U);
    EXPECT_EQ(readGuest<u8>(tls.value().variablesStart()), 9U);
}

TEST_F(GuestTlsTest, AHugeAlignmentAlignsTheThreadPointerToo) {
    const auto tls = cpu::GuestTls::create(space, tlsBase, {0, 0, 40, 4096});

    ASSERT_TRUE(tls.ok()) << tls.error();
    EXPECT_EQ(tls.value().threadPointer() % 4096, 0U);
    EXPECT_EQ(tls.value().threadPointer() - tls.value().variablesStart(), 4096U);
}

TEST_F(GuestTlsTest, ThreadsDoNotShareTheirBlocks) {
    mapImage({7});
    const auto first = cpu::GuestTls::create(space, tlsBase, {imageBase, 1, 8, 8});
    const auto second = cpu::GuestTls::create(space, tlsBase + 0x20'0000, {imageBase, 1, 8, 8});
    ASSERT_TRUE(first.ok() && second.ok());

    *memory::AddressSpace::hostPointer(first.value().variablesStart()) = 99;

    EXPECT_EQ(readGuest<u8>(second.value().variablesStart()), 7U);
}

TEST_F(GuestTlsTest, ReleasesItsMemoryWhenDestroyed) {
    {
        const auto tls = cpu::GuestTls::create(space, tlsBase);
        ASSERT_TRUE(tls.ok());
        EXPECT_EQ(space.regionCount(), 1U);
    }

    EXPECT_EQ(space.regionCount(), 0U);
}

TEST_F(GuestTlsTest, MovingTransfersOwnership) {
    auto first = cpu::GuestTls::create(space, tlsBase);
    ASSERT_TRUE(first.ok());
    const GuestAddr pointer = first.value().threadPointer();

    cpu::GuestTls second = std::move(first).value();

    EXPECT_EQ(second.threadPointer(), pointer);
    EXPECT_EQ(space.regionCount(), 1U);
}

TEST_F(GuestTlsTest, RejectsAnUnalignedBase) {
    EXPECT_FALSE(cpu::GuestTls::create(space, tlsBase + 0x1000).ok());
}

TEST_F(GuestTlsTest, RejectsABadAlignment) {
    EXPECT_FALSE(cpu::GuestTls::create(space, tlsBase, {0, 0, 8, 0}).ok());
    EXPECT_FALSE(cpu::GuestTls::create(space, tlsBase, {0, 0, 8, 24}).ok());
    EXPECT_FALSE(cpu::GuestTls::create(space, tlsBase, {0, 0, 8, memory::guestPageSize * 2}).ok());
    EXPECT_EQ(space.regionCount(), 0U);
}

TEST_F(GuestTlsTest, RejectsMoreInitializedDataThanTotalSize) {
    mapImage({1, 2, 3, 4});

    EXPECT_FALSE(cpu::GuestTls::create(space, tlsBase, {imageBase, 4, 2, 1}).ok());
}

TEST_F(GuestTlsTest, RejectsInitializedDataThatIsNotMapped) {
    const auto tls = cpu::GuestTls::create(space, tlsBase, {imageBase, 8, 8, 8});

    EXPECT_FALSE(tls.ok());
    EXPECT_EQ(space.regionCount(), 0U);
}

TEST_F(GuestTlsTest, FailsCleanlyWhenTheRangeIsTaken) {
    ASSERT_TRUE(space.map(tlsBase, memory::guestPageSize, platform::readWrite, "taken"));

    EXPECT_FALSE(cpu::GuestTls::create(space, tlsBase).ok());
    EXPECT_EQ(space.regionCount(), 1U);
}
