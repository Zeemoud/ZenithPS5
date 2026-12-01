// SPDX-License-Identifier: GPL-2.0-only
#include "common/log.hpp"
#include "cpu/guest_call.hpp"
#include "cpu/guest_tls.hpp"
#include "cpu/stub_table.hpp"

#include <cstring>
#include <gtest/gtest.h>
#include <vector>

using namespace zenith;

namespace {

constexpr GuestAddr codeBase = 0x2000'0000'0000ULL;
constexpr GuestAddr stubBase = 0x2000'0010'0000ULL;
constexpr GuestAddr stackBase = 0x2000'0020'0000ULL;
constexpr GuestAddr tlsBase = 0x2000'0030'0000ULL;
constexpr GuestAddr innerCodeBase = 0x2000'0040'0000ULL;
constexpr GuestAddr innerStackBase = 0x2000'0050'0000ULL;
constexpr u64 stackSize = 256 * KiB;

// The FS base of the calling thread. Only used when the system has the FSGSBASE instructions.
u64 currentFs() {
    u64 value = 0;
    asm volatile("rdfsbase %0" : "=r"(value));
    return value;
}

// A thread-local variable of the host: reading it with the guest's FS installed would read the guest's memory.
thread_local u64 hostThreadLocal = 0x1234;

u64 hostFsAtCall = 0;

// Host function: reports whether it runs with the host's FS and an intact thread-local variable.
u64 hostChecksItsThreadPointer(u64, u64, u64, u64, u64, u64) noexcept {
    hostThreadLocal += 1;
    return (currentFs() == hostFsAtCall && hostThreadLocal == 0x1235) ? 1 : 0;
}

u64 hostExitsWith7(u64, u64, u64, u64, u64, u64) noexcept {
    cpu::exitGuest(7);
}

// Host function that calls guest code again, without thread-local storage (a nested guest call).
const cpu::GuestStack* nestedStack = nullptr;
GuestAddr nestedEntry = 0;

u64 hostCallsGuestAgain(u64, u64, u64, u64, u64, u64) noexcept {
    const auto result = cpu::callGuest(nestedEntry, *nestedStack);
    return result.ok() ? result.value() : ~0ULL;
}

void append(std::vector<u8>& code, std::initializer_list<u8> bytes) {
    code.insert(code.end(), bytes);
}

void appendU64(std::vector<u8>& code, u64 value) {
    u8 raw[sizeof(value)];
    std::memcpy(raw, &value, sizeof(value));
    code.insert(code.end(), raw, raw + sizeof(raw));
}

// mov rax, fs:[0]
void appendReadFsSelf(std::vector<u8>& code) {
    append(code, {0x64, 0x48, 0x8B, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00});
}

// sub rsp, 8 ; mov rax, <target> ; call rax ; add rsp, 8   (the call keeps the stack aligned)
void appendCall(std::vector<u8>& code, GuestAddr target) {
    append(code, {0x48, 0x83, 0xEC, 0x08, 0x48, 0xB8});
    appendU64(code, target);
    append(code, {0xFF, 0xD0, 0x48, 0x83, 0xC4, 0x08});
}

} // namespace

class ThreadPointerTest : public ::testing::Test {
protected:
    void SetUp() override {
        log::setLevel(log::Level::Off);
        if (!cpu::threadPointerSwitchingAvailable()) {
            GTEST_SKIP() << "the FSGSBASE instructions are not available";
        }
    }
    void TearDown() override { log::setLevel(log::Level::Info); }

    bool loadCode(const std::vector<u8>& code) {
        if (!space.map(codeBase, memory::guestPageSize, platform::readWrite, "code")) {
            return false;
        }
        std::memcpy(memory::AddressSpace::hostPointer(codeBase), code.data(), code.size());
        return space.protect(codeBase, memory::guestPageSize, platform::readExecute);
    }

    memory::AddressSpace space;
};

TEST_F(ThreadPointerTest, TheGuestSeesItsThreadPointerThroughFs) {
    std::vector<u8> code;
    appendReadFsSelf(code);
    append(code, {0xC3});
    ASSERT_TRUE(loadCode(code));
    auto stack = cpu::GuestStack::create(space, stackBase, stackSize, "stack");
    auto tls = cpu::GuestTls::create(space, tlsBase);
    ASSERT_TRUE(stack.ok() && tls.ok());

    const auto result = cpu::callGuest(codeBase, stack.value(), {}, &tls.value());

    ASSERT_TRUE(result.ok()) << result.error();
    EXPECT_EQ(result.value(), tls.value().threadPointer());
}

TEST_F(ThreadPointerTest, TheGuestReadsItsThreadLocalVariables) {
    ASSERT_TRUE(space.map(stubBase, memory::guestPageSize, platform::readWrite, "image"));
    const u64 initial = 0x1122334455667788ULL;
    std::memcpy(memory::AddressSpace::hostPointer(stubBase), &initial, sizeof(initial));

    // mov rax, fs:[-16] ; add rax, fs:[-8] ; ret   (an initialized variable and a zero-initialized one)
    std::vector<u8> code;
    append(code, {0x64, 0x48, 0x8B, 0x04, 0x25, 0xF0, 0xFF, 0xFF, 0xFF});
    append(code, {0x64, 0x48, 0x03, 0x04, 0x25, 0xF8, 0xFF, 0xFF, 0xFF});
    append(code, {0xC3});
    ASSERT_TRUE(loadCode(code));
    auto stack = cpu::GuestStack::create(space, stackBase, stackSize, "stack");
    auto tls = cpu::GuestTls::create(space, tlsBase, {stubBase, 8, 16, 8});
    ASSERT_TRUE(stack.ok() && tls.ok());

    const auto result = cpu::callGuest(codeBase, stack.value(), {}, &tls.value());

    ASSERT_TRUE(result.ok()) << result.error();
    EXPECT_EQ(result.value(), initial);
}

TEST_F(ThreadPointerTest, TheGuestWritesStayInItsThreadLocalStorage) {
    // mov qword ptr fs:[-8], 5 ; mov rax, fs:[-8] ; ret
    std::vector<u8> code;
    append(code, {0x64, 0x48, 0xC7, 0x04, 0x25, 0xF8, 0xFF, 0xFF, 0xFF, 0x05, 0x00, 0x00, 0x00});
    append(code, {0x64, 0x48, 0x8B, 0x04, 0x25, 0xF8, 0xFF, 0xFF, 0xFF});
    append(code, {0xC3});
    ASSERT_TRUE(loadCode(code));
    auto stack = cpu::GuestStack::create(space, stackBase, stackSize, "stack");
    auto tls = cpu::GuestTls::create(space, tlsBase, {0, 0, 8, 8});
    ASSERT_TRUE(stack.ok() && tls.ok());

    const auto result = cpu::callGuest(codeBase, stack.value(), {}, &tls.value());

    ASSERT_TRUE(result.ok()) << result.error();
    EXPECT_EQ(result.value(), 5U);
    u64 stored = 0;
    std::memcpy(&stored, memory::AddressSpace::hostPointer(tls.value().variablesStart()), sizeof(stored));
    EXPECT_EQ(stored, 5U);
}

TEST_F(ThreadPointerTest, TheHostFsIsBackWhenTheCallReturns) {
    std::vector<u8> code = {0xC3};
    ASSERT_TRUE(loadCode(code));
    auto stack = cpu::GuestStack::create(space, stackBase, stackSize, "stack");
    auto tls = cpu::GuestTls::create(space, tlsBase);
    ASSERT_TRUE(stack.ok() && tls.ok());
    const u64 before = currentFs();

    ASSERT_TRUE(cpu::callGuest(codeBase, stack.value(), {}, &tls.value()).ok());

    EXPECT_EQ(currentFs(), before);
    EXPECT_EQ(hostThreadLocal, 0x1234U); // thread-local variables of the host still work
}

TEST_F(ThreadPointerTest, AGuestCallWithoutThreadLocalStorageLeavesFsAlone) {
    std::vector<u8> code;
    appendReadFsSelf(code);
    append(code, {0xC3});
    ASSERT_TRUE(loadCode(code));
    auto stack = cpu::GuestStack::create(space, stackBase, stackSize, "stack");
    ASSERT_TRUE(stack.ok());

    const auto result = cpu::callGuest(codeBase, stack.value());

    ASSERT_TRUE(result.ok());
    EXPECT_EQ(result.value(), currentFs());
}

namespace {

// The guest stores the host function's answer in its thread-local variable at fs:[-8], then returns fs:0:
//   push rbx ; mov rax, <stub> ; call rax ; mov fs:[-8], rax ; mov rax, fs:[0] ; pop rbx ; ret
std::vector<u8> callStubThenReadFs(GuestAddr stub) {
    std::vector<u8> code;
    append(code, {0x53, 0x48, 0xB8});
    appendU64(code, stub);
    append(code, {0xFF, 0xD0});
    append(code, {0x64, 0x48, 0x89, 0x04, 0x25, 0xF8, 0xFF, 0xFF, 0xFF}); // mov fs:[-8], rax
    appendReadFsSelf(code);
    append(code, {0x5B, 0xC3});
    return code;
}

u64 storedAnswer(const cpu::GuestTls& tls) {
    u64 answer = 0;
    std::memcpy(&answer, memory::AddressSpace::hostPointer(tls.variablesStart()), sizeof(answer));
    return answer;
}

} // namespace

TEST_F(ThreadPointerTest, AHostFunctionRunsWithTheHostFsAndTheGuestGetsItsOwnBack) {
    auto stubs =
        cpu::StubTable::create(space, stubBase, 4, cpu::StubTable::stubSize, cpu::StubMode::SwitchThreadPointer);
    ASSERT_TRUE(stubs.ok());
    const auto stub = stubs.value().add(hostChecksItsThreadPointer);
    ASSERT_TRUE(stub.ok());
    ASSERT_TRUE(loadCode(callStubThenReadFs(stub.value())));
    auto stack = cpu::GuestStack::create(space, stackBase, stackSize, "stack");
    auto tls = cpu::GuestTls::create(space, tlsBase, {0, 0, 8, 8});
    ASSERT_TRUE(stack.ok() && tls.ok());
    hostFsAtCall = currentFs();

    const auto result = cpu::callGuest(codeBase, stack.value(), {}, &tls.value());

    ASSERT_TRUE(result.ok()) << result.error();
    EXPECT_EQ(result.value(), tls.value().threadPointer()); // the guest has its own FS again after the call
    EXPECT_EQ(storedAnswer(tls.value()), 1U);               // the host function had the host's FS and its variable
    EXPECT_EQ(hostThreadLocal, 0x1235U);
    hostThreadLocal = 0x1234;
}

TEST_F(ThreadPointerTest, ExitGuestFromAHostFunctionRestoresTheHostFs) {
    auto stubs =
        cpu::StubTable::create(space, stubBase, 4, cpu::StubTable::stubSize, cpu::StubMode::SwitchThreadPointer);
    ASSERT_TRUE(stubs.ok());
    const auto stub = stubs.value().add(hostExitsWith7);
    ASSERT_TRUE(stub.ok());
    std::vector<u8> code;
    appendCall(code, stub.value());
    append(code, {0xC3});
    ASSERT_TRUE(loadCode(code));
    auto stack = cpu::GuestStack::create(space, stackBase, stackSize, "stack");
    auto tls = cpu::GuestTls::create(space, tlsBase);
    ASSERT_TRUE(stack.ok() && tls.ok());
    const u64 before = currentFs();

    const auto result = cpu::callGuest(codeBase, stack.value(), {}, &tls.value());

    ASSERT_TRUE(result.ok()) << result.error();
    EXPECT_EQ(result.value(), 7U);
    EXPECT_EQ(currentFs(), before);
    EXPECT_EQ(hostThreadLocal, 0x1234U);
}

TEST_F(ThreadPointerTest, ANestedGuestCallWithoutThreadLocalStorageRunsWithTheHostFs) {
    auto stubs =
        cpu::StubTable::create(space, stubBase, 4, cpu::StubTable::stubSize, cpu::StubMode::SwitchThreadPointer);
    ASSERT_TRUE(stubs.ok());
    const auto stub = stubs.value().add(hostCallsGuestAgain);
    ASSERT_TRUE(stub.ok());
    ASSERT_TRUE(loadCode(callStubThenReadFs(stub.value())));

    // The inner guest function returns fs:0.
    std::vector<u8> inner;
    appendReadFsSelf(inner);
    append(inner, {0xC3});
    ASSERT_TRUE(space.map(innerCodeBase, memory::guestPageSize, platform::readWrite, "inner code"));
    std::memcpy(memory::AddressSpace::hostPointer(innerCodeBase), inner.data(), inner.size());
    ASSERT_TRUE(space.protect(innerCodeBase, memory::guestPageSize, platform::readExecute));

    auto stack = cpu::GuestStack::create(space, stackBase, stackSize, "stack");
    auto innerStack = cpu::GuestStack::create(space, innerStackBase, stackSize, "inner stack");
    auto tls = cpu::GuestTls::create(space, tlsBase, {0, 0, 8, 8});
    ASSERT_TRUE(stack.ok() && innerStack.ok() && tls.ok());
    nestedStack = &innerStack.value();
    nestedEntry = innerCodeBase;

    const auto result = cpu::callGuest(codeBase, stack.value(), {}, &tls.value());

    ASSERT_TRUE(result.ok()) << result.error();
    EXPECT_EQ(result.value(), tls.value().threadPointer()); // back in the outer guest: its own FS again
    EXPECT_EQ(storedAnswer(tls.value()), currentFs());      // the inner guest ran with the host's FS
}

TEST_F(ThreadPointerTest, SeveralCallsInARowKeepWorking) {
    std::vector<u8> code;
    appendReadFsSelf(code);
    append(code, {0xC3});
    ASSERT_TRUE(loadCode(code));
    auto stack = cpu::GuestStack::create(space, stackBase, stackSize, "stack");
    auto tls = cpu::GuestTls::create(space, tlsBase);
    ASSERT_TRUE(stack.ok() && tls.ok());

    for (int i = 0; i < 100; ++i) {
        const auto result = cpu::callGuest(codeBase, stack.value(), {}, &tls.value());
        ASSERT_TRUE(result.ok());
        ASSERT_EQ(result.value(), tls.value().threadPointer());
    }
}
