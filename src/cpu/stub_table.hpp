// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "common/result.hpp"
#include "common/types.hpp"
#include "memory/address_space.hpp"

namespace zenith::cpu {

// A host function callable from guest code. It receives the six integer argument registers and
// returns the value placed in RAX. It runs natively, on the guest stack, with guest-ABI alignment.
// It must not throw: an exception cannot cross guest frames (hence noexcept).
using HostFunction = u64 (*)(u64, u64, u64, u64, u64, u64) noexcept;

// How a stub reaches its host function.
enum class StubMode {
    // The stub jumps straight to the host function:
    //   movabs r11, <host function>   ; r11 is a scratch register in the System V ABI
    //   jmp    r11
    // The host function runs with whatever FS register the guest has: right for guest code that runs with the
    // host's FS (no thread-local storage).
    Direct,

    // The stub jumps to a thunk that puts the host's FS register in place around the call, then back to the guest's
    // (see callGuest() with thread-local storage):
    //   movabs r11, <host function>
    //   jmp    [rip + <cell>]         ; the cell, after the last slot, holds the address of the thunk
    // Without a guest FS the thunk jumps straight to the host function: this mode is always safe to use, at the
    // price of a few instructions, and it needs a guest call made with callGuest() (it sets up what the thunk reads).
    SwitchThreadPointer,
};

// A table of small code stubs in guest memory. Each stub, when called by guest code, jumps to a host
// function. This is the bridge used by the HLE: imports of guest code are resolved to stub addresses.
//
// Add all the stubs before running guest code: adding one briefly makes the table writable.
// The mappings are released when the object is destroyed, so it must not outlive its AddressSpace.
class StubTable {
public:
    static constexpr u64 stubSize = 16;   // default slot size
    static constexpr u64 idStubSize = 32; // slot size needed by addWithId()

    // Every stub takes one slot of `slotSize` bytes, so stub n is at base + n * slotSize. In SwitchThreadPointer mode
    // the table also holds one 8-byte cell after the last slot.
    [[nodiscard]] static Result<StubTable> create(memory::AddressSpace& space, GuestAddr base, u64 capacity,
                                                  u64 slotSize = stubSize, StubMode mode = StubMode::Direct);

    ~StubTable();

    StubTable(const StubTable&) = delete;
    StubTable& operator=(const StubTable&) = delete;
    StubTable(StubTable&& other) noexcept;
    StubTable& operator=(StubTable&& other) noexcept;

    // Creates a stub for `function` and returns its guest address.
    [[nodiscard]] Result<GuestAddr> add(HostFunction function);

    // Like add(), but the stub first puts `id` in the first argument register (RDI): the host function learns
    // which stub was called, at the price of losing the guest's own first argument. This is how one host
    // function can serve many stubs (for example to report which unimplemented function was called).
    // Needs slots of at least idStubSize bytes.
    [[nodiscard]] Result<GuestAddr> addWithId(HostFunction function, u32 id);

    u64 size() const { return count_; }
    u64 capacity() const { return capacity_; }
    u64 slotSize() const { return slotSize_; }
    StubMode mode() const { return mode_; }

private:
    StubTable(memory::AddressSpace& space, GuestAddr base, u64 capacity, u64 slotSize, u64 regionSize, StubMode mode)
        : space_(&space), base_(base), capacity_(capacity), slotSize_(slotSize), regionSize_(regionSize), mode_(mode) {}
    void release();

    // Writes `code` into the next slot (padded with int3) and returns its address.
    [[nodiscard]] Result<GuestAddr> emit(const u8* code, usize length);

    // Where the jump to the thunk is stored (SwitchThreadPointer mode).
    GuestAddr thunkCell() const { return base_ + capacity_ * slotSize_; }

    memory::AddressSpace* space_ = nullptr;
    GuestAddr base_ = 0;
    u64 capacity_ = 0;
    u64 slotSize_ = stubSize;
    u64 regionSize_ = 0;
    StubMode mode_ = StubMode::Direct;
    u64 count_ = 0;
};

} // namespace zenith::cpu
