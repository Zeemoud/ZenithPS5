// SPDX-License-Identifier: GPL-2.0-only
#include "cpu/guest_call.hpp"

#include "common/attributes.hpp"
#include "common/log.hpp"
#include "cpu/crash_handler.hpp"

#include <cstddef>
#include <cstdint>
#include <sys/auxv.h>
#include <sys/syscall.h>
#include <unistd.h>

// Layout shared with the assembly below.
struct ZenithEnterContext {
    zenith::u64 entry;
    zenith::u64 stackTop;
    zenith::u64 args[6];
    zenith::u64 hostStackPointer; // written by zenith_cpu_enter, used by zenith_cpu_leave
    zenith::u64 guestFs;          // FS base to install while the guest runs; 0: leave FS alone
    zenith::u64 hostFs;           // FS base to put back when the guest returns (only used if guestFs is not 0)
};
static_assert(sizeof(ZenithEnterContext) == 88);
static_assert(offsetof(ZenithEnterContext, stackTop) == 8);
static_assert(offsetof(ZenithEnterContext, args) == 16);
static_assert(offsetof(ZenithEnterContext, hostStackPointer) == 64);
static_assert(offsetof(ZenithEnterContext, guestFs) == 72);
static_assert(offsetof(ZenithEnterContext, hostFs) == 80);

// What the assembly (the stub thunk and the crash handler) finds through the GS register, which callGuest() points
// at the thread's state while guest code runs. GS is otherwise unused by the host.
struct ZenithThreadState {
    zenith::u64 hostFs;  // gs:[0]  the host's FS base, valid while a guest call with thread-local storage runs
    zenith::u64 guestFs; // gs:[8]  the guest's FS base, or 0 if the guest runs with the host's
};
static_assert(offsetof(ZenithThreadState, hostFs) == 0);
static_assert(offsetof(ZenithThreadState, guestFs) == 8);

// Non-zero if the CPU and the kernel let user mode set FS and GS directly (FSGSBASE). Read by the assembly.
// Initialized before main: AT_HWCAP2 bit 1 is HWCAP2_FSGSBASE.
extern "C" unsigned char zenith_has_fsgsbase;
unsigned char zenith_has_fsgsbase = (getauxval(AT_HWCAP2) & 2UL) != 0 ? 1 : 0;

extern "C" zenith::u64 zenith_cpu_enter(ZenithEnterContext* context);
extern "C" [[noreturn]] void zenith_cpu_leave(ZenithEnterContext* context, zenith::u64 value);
extern "C" void zenith_host_thunk(); // only its address is used: see StubMode::SwitchThreadPointer

// zenith_cpu_enter(context): switches to the guest stack, loads the argument registers, calls the guest
// entry point and switches back. The host's callee-saved registers are saved and restored; the host stack
// pointer is kept in r12, which a System V conforming guest function preserves.
// `call` pushes the return address, so the guest sees RSP = top - 8, exactly as after a normal call.
//
// When the context has a guest FS, it is installed just before the call and the host's is put back as soon as the
// guest returns. (zenith_cpu_leave needs no such step: it is only reached from host code, which already has the
// host's FS back, see zenith_host_thunk.)
//
// zenith_host_thunk: where the stubs of a table in StubMode::SwitchThreadPointer jump, with r11 = the host function.
// Without a guest FS (gs:[8] is 0) it just jumps to the host function. With one, it puts the host's FS in place,
// calls the host function, and puts the guest's FS back before returning to the guest. rbx (callee-saved) keeps
// the guest's FS across the call; the argument registers and the result registers are not touched. On entry RSP is
// 8 modulo 16 (the guest just called the stub); after the push and the call the host function sees the same
// alignment as if the guest had called it directly.
//
// zenith_crash_entry: the signal handler. It runs on the faulting thread, so first of all the host's FS must be put
// back if the guest's is installed (the real handler uses thread-local variables and the stack protector).
//
// zenith_cpu_leave(context, value): ends the call in progress from anywhere inside it (typically a host
// function running on the guest stack): it restores the host stack pointer saved by zenith_cpu_enter,
// restores the host registers and returns `value` from zenith_cpu_enter. The frames in between are dropped.
// clang-format off
asm(R"(
    .text
    .p2align 4
    .globl zenith_cpu_enter
    .type zenith_cpu_enter, @function
zenith_cpu_enter:
    .intel_syntax noprefix
    push rbp
    push rbx
    push r12
    push r13
    push r14
    push r15
    mov [rdi + 64], rsp
    mov r12, rsp
    mov r13, rdi
    mov rax, [r13 + 0]
    mov rsp, [r13 + 8]
    mov rdi, [r13 + 16]
    mov rsi, [r13 + 24]
    mov rdx, [r13 + 32]
    mov rcx, [r13 + 40]
    mov r8,  [r13 + 48]
    mov r9,  [r13 + 56]
    mov r10, [r13 + 72]
    test r10, r10
    jz 1f
    wrfsbase r10
1:
    call rax
    mov rcx, [r13 + 72]
    test rcx, rcx
    jz 2f
    mov rcx, [r13 + 80]
    wrfsbase rcx
2:
    mov rsp, r12
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    pop rbp
    ret
    .att_syntax prefix
    .size zenith_cpu_enter, .-zenith_cpu_enter

    .p2align 4
    .globl zenith_cpu_leave
    .type zenith_cpu_leave, @function
zenith_cpu_leave:
    .intel_syntax noprefix
    mov rsp, [rdi + 64]
    mov rax, rsi
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    pop rbp
    ret
    .att_syntax prefix
    .size zenith_cpu_leave, .-zenith_cpu_leave

    .p2align 4
    .globl zenith_host_thunk
    .type zenith_host_thunk, @function
zenith_host_thunk:
    .intel_syntax noprefix
    cmp qword ptr gs:[8], 0
    jne 1f
    jmp r11
1:
    push rbx
    rdfsbase rbx
    mov r10, gs:[0]
    wrfsbase r10
    call r11
    wrfsbase rbx
    pop rbx
    ret
    .att_syntax prefix
    .size zenith_host_thunk, .-zenith_host_thunk

    .p2align 4
    .globl zenith_crash_entry
    .type zenith_crash_entry, @function
zenith_crash_entry:
    .intel_syntax noprefix
    cmp byte ptr [rip + zenith_has_fsgsbase], 0
    je 1f
    rdgsbase rax
    test rax, rax
    jz 1f
    cmp qword ptr gs:[8], 0
    je 1f
    mov rax, gs:[0]
    wrfsbase rax
1:
    jmp zenith_crash_handle@PLT
    .att_syntax prefix
    .size zenith_crash_entry, .-zenith_crash_entry
)");
// clang-format on

namespace zenith::cpu {
namespace {

// The guest call in progress on this thread (innermost one), if any.
thread_local ZenithEnterContext* currentCall = nullptr;

// What the assembly finds through GS (see ZenithThreadState). One per thread.
thread_local ZenithThreadState threadState{};

constexpr int archSetGs = 0x1001; // ARCH_SET_GS and ARCH_GET_GS, as in <asm/prctl.h>
constexpr int archGetGs = 0x1004;

bool hasFsGsBase() {
    return zenith_has_fsgsbase != 0;
}

// The FSGSBASE instructions are only used after hasFsGsBase() said they exist. (The instructions are accepted by
// the assembler whatever the -m flags are, hence the inline assembly rather than the compiler's intrinsics.)
u64 readFsBase() {
    u64 value = 0;
    asm volatile("rdfsbase %0" : "=r"(value));
    return value;
}

u64 readGsBase() {
    u64 value = 0;
    if (hasFsGsBase()) {
        asm volatile("rdgsbase %0" : "=r"(value));
    } else {
        syscall(SYS_arch_prctl, archGetGs, &value);
    }
    return value;
}

void writeGsBase(u64 value) {
    if (hasFsGsBase()) {
        asm volatile("wrgsbase %0" : : "r"(value));
    } else {
        syscall(SYS_arch_prctl, archSetGs, value);
    }
}

} // namespace

bool threadPointerSwitchingAvailable() {
    return hasFsGsBase();
}

Result<u64> callGuest(GuestAddr entry, const GuestStack& stack, const GuestArgs& args, const GuestTls* tls) {
    const auto region = stack.space().find(entry);
    if (!region.has_value() || !platform::hasFlag(region->protection, platform::Protection::Execute)) {
        return makeError("cannot call {:#x}: not inside an executable region", entry);
    }
    if (tls != nullptr && !hasFsGsBase()) {
        return makeError("cannot run guest code with thread-local storage: this system does not let a program set the "
                         "FS register (the FSGSBASE instructions: Linux 5.9 or newer, on a CPU that has them)");
    }

    ZenithEnterContext context{};
    context.entry = entry;
    context.stackTop = stack.top();
    for (usize i = 0; i < args.size(); ++i) {
        context.args[i] = args[i];
    }
    if (tls != nullptr) {
        context.guestFs = tls->threadPointer();
        context.hostFs = readFsBase();
    }

    ZENITH_LOG_TRACE(Cpu, "entering guest code at {:#x}", entry);
    // Published for the crash handler (see crash_handler.hpp).
    GuestCallInfo info;
    info.entry = entry;
    info.stackBase = stack.base();
    info.guardEnd = stack.base() + stackGuardSize;
    info.stackTop = stack.top();

    // GS points at this thread's state for the duration of the call, so the stubs and the crash handler can find
    // the host's and the guest's FS. A nested call (a host function called by the guest calls guest code again)
    // saves what it replaces.
    const u64 outerGs = readGsBase();
    const u64 stateAddress = static_cast<u64>(reinterpret_cast<std::uintptr_t>(&threadState));
    const ZenithThreadState outerState = threadState;
    threadState.hostFs = context.hostFs;
    threadState.guestFs = context.guestFs;
    if (outerGs != stateAddress) {
        writeGsBase(stateAddress);
    }

    ZenithEnterContext* const outerCall = currentCall;
    const GuestCallInfo* const outerInfo = detail::exchangeCurrentGuestCall(&info);
    currentCall = &context;
    const u64 result = zenith_cpu_enter(&context);
    currentCall = outerCall;
    detail::exchangeCurrentGuestCall(outerInfo);

    threadState = outerState;
    if (outerGs != stateAddress) {
        writeGsBase(outerGs);
    }
    ZENITH_LOG_TRACE(Cpu, "guest code returned {:#x}", result);
    return result;
}

namespace detail {

u64 hostThunkAddress() {
    return static_cast<u64>(reinterpret_cast<std::uintptr_t>(&zenith_host_thunk));
}

} // namespace detail

ZENITH_NO_SANITIZE_ADDRESS void exitGuest(u64 value) {
    ZENITH_VERIFY(currentCall != nullptr, "exitGuest called outside of a guest call");
    zenith_cpu_leave(currentCall, value);
}

} // namespace zenith::cpu
