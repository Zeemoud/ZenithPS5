// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "common/result.hpp"
#include "common/types.hpp"
#include "cpu/guest_stack.hpp"
#include "cpu/guest_tls.hpp"

#include <array>

namespace zenith::cpu {

// Integer/pointer arguments of a guest call, passed in RDI, RSI, RDX, RCX, R8, R9 (System V x86-64 ABI,
// which the PS5 uses).
using GuestArgs = std::array<u64, 6>;

// Calls the guest function at `entry`, on `stack`, as if from host code, and returns its RAX.
//
// The guest code runs natively on the calling thread. It must follow the System V ABI (preserve the
// callee-saved registers, return with `ret`). A fault in guest code is not recovered: it takes the
// process down. Fails (without running anything) if `entry` is not in an executable region.
//
// With `tls`, the guest's FS register holds the thread pointer of that thread-local storage while guest code
// runs, so the guest reads its thread-local variables as %fs:offset. The host needs its own FS for itself (the
// C++ runtime, errno, the stack protector...), so the register is switched at every crossing: the host's FS is
// back in place whenever host code runs, including a host function called from the guest through a stub made in
// StubMode::SwitchThreadPointer, and when callGuest() returns. Without `tls` the guest runs with the host's FS and
// must not touch it. Using `tls` needs the FSGSBASE instructions (Linux 5.9 or newer, on a CPU that has them):
// callGuest() fails, without running anything, if they are missing.
[[nodiscard]] Result<u64> callGuest(GuestAddr entry, const GuestStack& stack, const GuestArgs& args = {},
                                    const GuestTls* tls = nullptr);

// True if the host lets a program set the FS and GS base registers directly (the FSGSBASE instructions), which
// guest thread-local storage needs.
[[nodiscard]] bool threadPointerSwitchingAvailable();

// Ends the guest call in progress: callGuest() returns `value`, as if the guest function had returned it.
//
// Only valid from a host function that guest code called (see StubTable). The host frames between that
// function and callGuest() are abandoned: their destructors do not run, so call this when nothing in
// those frames needs cleanup. Calling it outside of a guest call is a fatal error.
[[noreturn]] void exitGuest(u64 value);

namespace detail {

// Address of the host code the stubs of StubMode::SwitchThreadPointer jump to.
u64 hostThunkAddress();

} // namespace detail

} // namespace zenith::cpu
