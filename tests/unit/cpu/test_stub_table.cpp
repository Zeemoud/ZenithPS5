// SPDX-License-Identifier: GPL-2.0-only
#include "common/log.hpp"
#include "cpu/guest_call.hpp"
#include "cpu/stub_table.hpp"

#include <cstring>
#include <gtest/gtest.h>
#include <utility>

using namespace zenith;

namespace {

constexpr GuestAddr stubBase = 0x2000'0010'0000ULL;

u64 hostNoop(u64, u64, u64, u64, u64, u64) noexcept {
    return 0;
}

} // namespace

class StubTableTest : public ::testing::Test {
protected:
    void SetUp() override { log::setLevel(log::Level::Off); }
    void TearDown() override { log::setLevel(log::Level::Info); }

    memory::AddressSpace space;
};

TEST_F(StubTableTest, HandsOutConsecutiveStubs) {
    auto table = cpu::StubTable::create(space, stubBase, 8);
    ASSERT_TRUE(table.ok()) << table.error();

    const auto first = table.value().add(hostNoop);
    const auto second = table.value().add(hostNoop);

    ASSERT_TRUE(first.ok());
    ASSERT_TRUE(second.ok());
    EXPECT_EQ(first.value(), stubBase);
    EXPECT_EQ(second.value(), stubBase + cpu::StubTable::stubSize);
    EXPECT_EQ(table.value().size(), 2U);
}

TEST_F(StubTableTest, StubsLiveInExecutableMemory) {
    auto table = cpu::StubTable::create(space, stubBase, 8);
    ASSERT_TRUE(table.ok());
    ASSERT_TRUE(table.value().add(hostNoop).ok());

    const auto region = space.find(stubBase);
    ASSERT_TRUE(region.has_value());
    EXPECT_EQ(region->protection, platform::readExecute);
}

TEST_F(StubTableTest, RefusesToGrowBeyondItsCapacity) {
    auto table = cpu::StubTable::create(space, stubBase, 2);
    ASSERT_TRUE(table.ok());
    ASSERT_TRUE(table.value().add(hostNoop).ok());
    ASSERT_TRUE(table.value().add(hostNoop).ok());

    const auto third = table.value().add(hostNoop);

    ASSERT_FALSE(third.ok());
    EXPECT_NE(third.error().find("full"), std::string::npos);
}

TEST_F(StubTableTest, RejectsAZeroCapacity) {
    EXPECT_FALSE(cpu::StubTable::create(space, stubBase, 0).ok());
}

TEST_F(StubTableTest, ReleasesItsMemoryWhenDestroyed) {
    {
        auto table = cpu::StubTable::create(space, stubBase, 8);
        ASSERT_TRUE(table.ok());
    }

    EXPECT_EQ(space.regionCount(), 0U);
}

TEST_F(StubTableTest, SlotSizeSpacesTheStubs) {
    auto table = cpu::StubTable::create(space, stubBase, 8, cpu::StubTable::idStubSize);
    ASSERT_TRUE(table.ok()) << table.error();

    const auto first = table.value().add(hostNoop);
    const auto second = table.value().add(hostNoop);

    ASSERT_TRUE(first.ok());
    ASSERT_TRUE(second.ok());
    EXPECT_EQ(second.value() - first.value(), cpu::StubTable::idStubSize);
    EXPECT_EQ(table.value().slotSize(), cpu::StubTable::idStubSize);
}

TEST_F(StubTableTest, RejectsABadSlotSize) {
    EXPECT_FALSE(cpu::StubTable::create(space, stubBase, 8, 8).ok());
    EXPECT_FALSE(cpu::StubTable::create(space, stubBase, 8, 24).ok());
    EXPECT_EQ(space.regionCount(), 0U);
}

TEST_F(StubTableTest, StubsWithAnIdNeedBigSlots) {
    auto table = cpu::StubTable::create(space, stubBase, 8);
    ASSERT_TRUE(table.ok());

    EXPECT_FALSE(table.value().addWithId(hostNoop, 1).ok());
}

TEST_F(StubTableTest, ADirectTableHoldsOnlyItsSlots) {
    auto table = cpu::StubTable::create(space, stubBase, 8);
    ASSERT_TRUE(table.ok());

    EXPECT_EQ(table.value().mode(), cpu::StubMode::Direct);
    ASSERT_TRUE(table.value().add(hostNoop).ok());
    const u8* code = memory::AddressSpace::hostPointer(stubBase);
    EXPECT_EQ(code[10], 0x41); // jmp r11
    EXPECT_EQ(code[11], 0xFF);
    EXPECT_EQ(code[12], 0xE3);
}

TEST_F(StubTableTest, ASwitchingStubJumpsThroughACellThatHoldsTheThunk) {
    auto table =
        cpu::StubTable::create(space, stubBase, 8, cpu::StubTable::stubSize, cpu::StubMode::SwitchThreadPointer);
    ASSERT_TRUE(table.ok()) << table.error();
    EXPECT_EQ(table.value().mode(), cpu::StubMode::SwitchThreadPointer);

    const auto stub = table.value().add(hostNoop);

    ASSERT_TRUE(stub.ok());
    const u8* code = memory::AddressSpace::hostPointer(stub.value());
    EXPECT_EQ(code[0], 0x49); // movabs r11, <host function>
    EXPECT_EQ(code[1], 0xBB);
    EXPECT_EQ(code[10], 0xFF); // jmp [rip + displacement]
    EXPECT_EQ(code[11], 0x25);
    i32 displacement = 0;
    std::memcpy(&displacement, code + 12, sizeof(displacement));
    const GuestAddr cell = stub.value() + 16 + static_cast<GuestAddr>(static_cast<i64>(displacement));
    EXPECT_EQ(cell, stubBase + 8 * cpu::StubTable::stubSize); // right after the last slot
    u64 thunk = 0;
    std::memcpy(&thunk, memory::AddressSpace::hostPointer(cell), sizeof(thunk));
    EXPECT_EQ(thunk, cpu::detail::hostThunkAddress());
}

TEST_F(StubTableTest, ASwitchingStubWithAnIdFitsItsSlot) {
    auto table =
        cpu::StubTable::create(space, stubBase, 4, cpu::StubTable::idStubSize, cpu::StubMode::SwitchThreadPointer);
    ASSERT_TRUE(table.ok());

    const auto stub = table.value().addWithId(hostNoop, 0x1234);

    ASSERT_TRUE(stub.ok());
    const u8* code = memory::AddressSpace::hostPointer(stub.value());
    EXPECT_EQ(code[0], 0xBF); // mov edi, id
    EXPECT_EQ(code[15], 0xFF);
    EXPECT_EQ(code[16], 0x25);
    i32 displacement = 0;
    std::memcpy(&displacement, code + 17, sizeof(displacement));
    const GuestAddr cell = stub.value() + 21 + static_cast<GuestAddr>(static_cast<i64>(displacement));
    EXPECT_EQ(cell, stubBase + 4 * cpu::StubTable::idStubSize);
}

TEST_F(StubTableTest, ASwitchingTableSurvivesBeingMoved) {
    auto table =
        cpu::StubTable::create(space, stubBase, 2, cpu::StubTable::stubSize, cpu::StubMode::SwitchThreadPointer);
    ASSERT_TRUE(table.ok());

    cpu::StubTable moved = std::move(table).value();

    EXPECT_EQ(moved.mode(), cpu::StubMode::SwitchThreadPointer);
    EXPECT_TRUE(moved.add(hostNoop).ok());
}
