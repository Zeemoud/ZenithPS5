// SPDX-License-Identifier: GPL-2.0-only
#include "core/run_elf.hpp"

#include "common/log.hpp"
#include "core/program.hpp"
#include "cpu/guest_call.hpp"
#include "cpu/guest_stack.hpp"
#include "cpu/guest_tls.hpp"
#include "loader/elf/elf_file.hpp"
#include "memory/address_space.hpp"

namespace zenith::core {
namespace {

// Where the main guest stack goes. Far from the host's own mappings (AddressSanitizer, for one, reserves
// 0x5000'0000'0000 - 0x5400'0000'0000 for its allocator); a collision is reported as an error.
constexpr GuestAddr mainStackBase = 0x3000'0000'0000ULL;

// Where the thread-local storage of the main thread goes (its thread control block included): in the same far
// range as the stack, clear of the stack's 1 MiB default and of AddressSanitizer's reservation.
constexpr GuestAddr mainTlsBase = 0x3000'1000'0000ULL;

} // namespace

Result<u64> runElf(std::span<const u8> data, std::string_view name, const RunOptions& options) {
    const auto elf = loader::ElfFile::parse(data);
    if (!elf.ok()) {
        return makeError("{}: {}", name, elf.error());
    }

    memory::AddressSpace space; // declared first: destroyed last, after everything mapped in it

    // The bridge goes first, so a program that wants its addresses is refused by the loader.
    const auto bridge = installBridge(space);
    if (!bridge.ok()) {
        return makeError("{}: {}", name, bridge.error());
    }

    auto imports = ImportTable::create(space);
    if (!imports.ok()) {
        return makeError("{}: {}", name, imports.error());
    }
    registerTestLibrary(imports.value());

    ProgramOptions programOptions;
    programOptions.imageBase = options.imageBase;
    programOptions.libraries = options.libraries;

    const auto program = loadProgram(elf.value(), data, space, imports.value(), name, programOptions);
    if (!program.ok()) {
        return makeError("{}", program.error());
    }

    const auto stack = cpu::GuestStack::create(space, mainStackBase, options.stackSize, "main stack");
    if (!stack.ok()) {
        return makeError("{}: {}", name, stack.error());
    }

    // The main thread's thread-local storage: filled from the program's PT_TLS (empty if it has none), always with a
    // thread control block, since guest code may read the stack protector canary at %fs:0x28 even without it.
    cpu::TlsTemplate tlsTemplate;
    if (const auto& tls = program.value().tls(); tls.has_value()) {
        tlsTemplate = {tls->image, tls->fileSize, tls->memorySize, tls->alignment};
    }
    const auto tls = cpu::GuestTls::create(space, mainTlsBase, tlsTemplate);
    if (!tls.ok()) {
        return makeError("{}: {}", name, tls.error());
    }

    RunContext context;
    context.space = &space;
    context.imports = &imports.value();
    context.output = options.output;
    const ScopedRunContext scope(context);

    const auto initializers = initializationFunctions(program.value());
    const auto finalizers = finalizationFunctions(program.value());
    if (!initializers.ok() || !finalizers.ok()) {
        return makeError("{}: {}", name, initializers.ok() ? finalizers.error() : initializers.error());
    }

    // One step of the run. An error that stops the whole run is reported as a message, else the value returned.
    auto step = [&](GuestAddr function, const cpu::GuestArgs& arguments) -> Result<u64> {
        const auto outcome = cpu::callGuest(function, stack.value(), arguments, &tls.value());
        if (!context.failure.empty()) {
            return makeError("{}: {}", name, context.failure);
        }
        if (!outcome.ok()) {
            return makeError("{}: {}", name, outcome.error());
        }
        return outcome.value();
    };

    // Constructors first (the libraries' before the program's), then the program. They receive argc, argv, envp.
    u64 result = 0;
    bool exited = false;
    for (const GuestAddr function : initializers.value()) {
        ZENITH_LOG_DEBUG(Core, "running the initializer at {:#x}", function);
        const auto outcome = step(function, {0, 0, 0});
        if (!outcome.ok()) {
            return makeError("{}", outcome.error());
        }
        if (context.exitRequested) {
            result = context.exitCode; // the program asked to exit from a constructor: skip the rest
            exited = true;
            break;
        }
    }
    if (!exited) {
        ZENITH_LOG_INFO(Core, "running '{}' from {:#x}", name, program.value().entry());
        const auto outcome = step(program.value().entry(), {});
        if (!outcome.ok()) {
            return makeError("{}", outcome.error());
        }
        result = outcome.value();
    }

    // Destructors run in both cases, in the reverse order. An exit requested from one of them changes nothing.
    for (const GuestAddr function : finalizers.value()) {
        ZENITH_LOG_DEBUG(Core, "running the finalizer at {:#x}", function);
        const auto outcome = step(function, {0, 0, 0});
        if (!outcome.ok()) {
            return makeError("{}", outcome.error());
        }
    }
    return result;
}

} // namespace zenith::core
