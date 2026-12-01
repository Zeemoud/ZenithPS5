// SPDX-License-Identifier: GPL-2.0-only
#include "cpu/guest_tls.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

namespace zenith::cpu {
namespace {

constexpr u64 alignUp(u64 value, u64 alignment) {
    return (value + alignment - 1) / alignment * alignment;
}

// The thread pointer is at least this aligned (the TCB holds 16-byte data, and glibc-built code expects 64).
constexpr u64 minimumThreadPointerAlignment = 64;

} // namespace

Result<GuestTls> GuestTls::create(memory::AddressSpace& space, GuestAddr base, const TlsTemplate& tls) {
    if (base % memory::guestPageSize != 0) {
        return makeError("thread-local storage: base {:#x} is not aligned to {:#x}", base, memory::guestPageSize);
    }
    if (tls.alignment == 0 || (tls.alignment & (tls.alignment - 1)) != 0 || tls.alignment > memory::guestPageSize) {
        return makeError("thread-local storage: alignment {:#x} is not a power of two up to {:#x}", tls.alignment,
                         memory::guestPageSize);
    }
    if (tls.fileSize > tls.memorySize) {
        return makeError("thread-local storage: initialized size {:#x} is larger than the total size {:#x}",
                         tls.fileSize, tls.memorySize);
    }
    if (tls.memorySize > 1 * GiB) {
        return makeError("thread-local storage: {:#x} bytes is unreasonably large", tls.memorySize);
    }
    if (tls.fileSize > 0 && !space.isMapped(tls.image, tls.fileSize)) {
        return makeError("thread-local storage: the initialized data at {:#x} + {:#x} is not mapped", tls.image,
                         tls.fileSize);
    }

    // The linker places the variables at a fixed distance below the thread pointer: the size of the segment
    // rounded up to its alignment. The thread pointer itself is aligned for both the segment and the TCB.
    const u64 variablesSize = alignUp(tls.memorySize, tls.alignment);
    const u64 pointerAlignment = std::max(tls.alignment, minimumThreadPointerAlignment);
    const u64 threadPointerOffset = alignUp(variablesSize, pointerAlignment);
    const u64 size = alignUp(threadPointerOffset + tcbSize, memory::guestPageSize);

    if (!space.map(base, size, platform::readWrite, "thread-local storage")) {
        return makeError("thread-local storage: cannot map {:#x} bytes at {:#x}", size, base);
    }

    const GuestAddr threadPointer = base + threadPointerOffset;
    const GuestAddr variablesStart = threadPointer - variablesSize;

    // The mapping starts zero-filled: only the initialized data and the TCB fields need writing.
    if (tls.fileSize > 0) {
        std::memcpy(memory::AddressSpace::hostPointer(variablesStart), memory::AddressSpace::hostPointer(tls.image),
                    tls.fileSize);
    }
    u8* const tcb = memory::AddressSpace::hostPointer(threadPointer);
    std::memcpy(tcb + selfOffset, &threadPointer, sizeof(threadPointer));
    std::memcpy(tcb + selfOffset2, &threadPointer, sizeof(threadPointer));
    const u64 canary = stackGuardValue;
    std::memcpy(tcb + stackGuardOffset, &canary, sizeof(canary));

    return GuestTls(space, base, size, threadPointer, variablesStart);
}

GuestTls::~GuestTls() {
    release();
}

GuestTls::GuestTls(GuestTls&& other) noexcept
    : space_(std::exchange(other.space_, nullptr)), base_(std::exchange(other.base_, 0)),
      size_(std::exchange(other.size_, 0)), threadPointer_(std::exchange(other.threadPointer_, 0)),
      variablesStart_(std::exchange(other.variablesStart_, 0)) {}

GuestTls& GuestTls::operator=(GuestTls&& other) noexcept {
    if (this != &other) {
        release();
        space_ = std::exchange(other.space_, nullptr);
        base_ = std::exchange(other.base_, 0);
        size_ = std::exchange(other.size_, 0);
        threadPointer_ = std::exchange(other.threadPointer_, 0);
        variablesStart_ = std::exchange(other.variablesStart_, 0);
    }
    return *this;
}

void GuestTls::release() {
    if (space_ != nullptr) {
        static_cast<void>(space_->unmap(base_, size_));
        space_ = nullptr;
    }
}

} // namespace zenith::cpu
