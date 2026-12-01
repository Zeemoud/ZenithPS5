// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "common/result.hpp"
#include "common/types.hpp"
#include "memory/address_space.hpp"

namespace zenith::cpu {

// The template of the thread-local storage of a program: the PT_TLS segment of its ELF file.
// Every thread starts with a copy of `fileSize` bytes read from `image` (.tdata), followed by zeros up to
// `memorySize` (.tbss). An empty template (all zero) is a program without thread-local variables.
struct TlsTemplate {
    GuestAddr image = 0;
    u64 fileSize = 0;
    u64 memorySize = 0;
    u64 alignment = 1; // a power of two, at most one guest page
};

// The thread-local storage of one guest thread, mapped in the guest address space, and the thread control block
// (TCB) the guest finds through the FS register.
//
// Layout (the x86-64 "variant II" that the System V ABI and the linkers use for an executable, whose variables
// the linker addresses directly as %fs:offset, with a negative offset):
//
//         base                                         threadPointer()
//          |  padding  |  .tdata  |  .tbss  |  padding  |  TCB (tcbSize bytes)  |
//                      '-- the module's thread-local variables, memorySize bytes, ends at the thread pointer
//                          (rounded up to the alignment of the segment)
//
// The thread pointer is what the guest's FS register holds while guest code runs. The TCB starts with the
// fields every x86-64 toolchain expects: [fs:0x00] and [fs:0x10] hold the thread pointer itself (so `mov %fs:0, %rax`
// returns it), [fs:0x08] is the dynamic thread vector (null: only the executable has thread-local storage so far),
// [fs:0x28] is the stack protector canary. The rest of the TCB is zero.
//
// The mappings are released when the object is destroyed, so it must not outlive its AddressSpace.
class GuestTls {
public:
    static constexpr u64 tcbSize = 256;
    static constexpr u64 selfOffset = 0x00;
    static constexpr u64 dtvOffset = 0x08;
    static constexpr u64 selfOffset2 = 0x10;
    static constexpr u64 stackGuardOffset = 0x28;
    static constexpr u64 stackGuardValue = 0x5a656e6974685053ULL; // "ZenithPS"

    // Maps the block at `base` (a multiple of the guest page size) and fills it from `tls`. The initialized data
    // must be mapped and readable (the module is loaded before its thread-local storage is created).
    [[nodiscard]] static Result<GuestTls> create(memory::AddressSpace& space, GuestAddr base,
                                                 const TlsTemplate& tls = {});

    ~GuestTls();

    GuestTls(const GuestTls&) = delete;
    GuestTls& operator=(const GuestTls&) = delete;
    GuestTls(GuestTls&& other) noexcept;
    GuestTls& operator=(GuestTls&& other) noexcept;

    GuestAddr base() const { return base_; }
    u64 size() const { return size_; }

    // The value of the guest's FS register: the address of the TCB.
    GuestAddr threadPointer() const { return threadPointer_; }

    // Where the thread-local variables of the executable start: threadPointer() minus the segment size rounded up
    // to its alignment. A variable at offset `o` in the segment is at this address + o.
    GuestAddr variablesStart() const { return variablesStart_; }

private:
    GuestTls(memory::AddressSpace& space, GuestAddr base, u64 size, GuestAddr threadPointer, GuestAddr variablesStart)
        : space_(&space), base_(base), size_(size), threadPointer_(threadPointer), variablesStart_(variablesStart) {}
    void release();

    memory::AddressSpace* space_ = nullptr;
    GuestAddr base_ = 0;
    u64 size_ = 0;
    GuestAddr threadPointer_ = 0;
    GuestAddr variablesStart_ = 0;
};

} // namespace zenith::cpu
