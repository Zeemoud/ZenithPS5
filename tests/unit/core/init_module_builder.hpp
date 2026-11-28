// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "common/types.hpp"
#include "elf_builder.hpp"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace zenith::test {

// A synthetic module whose initialization and finalization functions each call an import with their own id as the
// first argument, so a test can see which ran, and in what order.
//
// Layout (link-time addresses): the entry point at 0, then the functions every 0x20 bytes; a data segment at
// 0x10000 holding the GOT slot of the import, then the arrays; the dynamic section at 0x20000.
struct InitModuleSpec {
    std::vector<u32> preinit = {};
    std::vector<u32> init = {};
    std::vector<u32> fini = {};
    std::vector<u64> rawInit = {}; // entries added to the initialization array as they are (0, -1...)
    std::optional<u32> dtInit = std::nullopt;
    std::optional<u32> dtFini = std::nullopt;
    std::vector<std::string> needed = {"libhost.so"};
    std::string importName = "record"; // the symbol every function calls
    u32 entryValue = 0;                // what the entry point returns
    std::vector<std::pair<i64, u64>> extraTags = {};
};

inline std::vector<u8> buildInitModule(const InitModuleSpec& spec) {
    using namespace loader::elf;

    constexpr u64 functionSize = 0x20;
    constexpr u64 gotSlot = 0x10000;
    constexpr u64 arrays = 0x10010;

    std::vector<u8> code;
    auto appendU32 = [&code](u32 value) {
        for (int i = 0; i < 4; ++i) {
            code.push_back(static_cast<u8>(value >> (8 * i)));
        }
    };
    auto padFunction = [&code]() {
        while (code.size() % functionSize != 0) {
            code.push_back(0xCC);
        }
    };

    // The entry point: mov eax, entryValue ; ret
    code.push_back(0xB8);
    appendU32(spec.entryValue);
    code.push_back(0xC3);
    padFunction();

    // One function per id: sub rsp, 8 ; mov edi, id ; call [rip + slot] ; add rsp, 8 ; ret
    auto addFunction = [&](u32 id) {
        const u64 offset = code.size();
        code.insert(code.end(), {0x48, 0x83, 0xEC, 0x08, 0xBF});
        appendU32(id);
        code.insert(code.end(), {0xFF, 0x15});
        appendU32(static_cast<u32>(gotSlot - (offset + 15))); // RIP after the call is at offset + 15
        code.insert(code.end(), {0x48, 0x83, 0xC4, 0x08, 0xC3});
        padFunction();
        return offset;
    };

    std::vector<u64> preinitFunctions;
    std::vector<u64> initFunctions;
    std::vector<u64> finiFunctions;
    for (const u32 id : spec.preinit) {
        preinitFunctions.push_back(addFunction(id));
    }
    const std::optional<u64> dtInitFunction =
        spec.dtInit ? std::optional<u64>(addFunction(*spec.dtInit)) : std::nullopt;
    for (const u32 id : spec.init) {
        initFunctions.push_back(addFunction(id));
    }
    const std::optional<u64> dtFiniFunction =
        spec.dtFini ? std::optional<u64>(addFunction(*spec.dtFini)) : std::nullopt;
    for (const u32 id : spec.fini) {
        finiFunctions.push_back(addFunction(id));
    }

    // The arrays, one after the other. Entries that are functions get a relative relocation, raw ones stay as given.
    std::vector<u8> data(arrays - gotSlot);
    std::vector<RelocationSpec> relocations = {{.offset = gotSlot, .type = relocGlobDat, .symbol = 1}};
    auto addArray = [&](const std::vector<u64>& functions, const std::vector<u64>& raw) {
        const u64 start = gotSlot + data.size();
        for (const u64 function : functions) {
            relocations.push_back({.offset = gotSlot + data.size(), .addend = static_cast<i64>(function)});
            data.resize(data.size() + sizeof(u64));
        }
        for (const u64 value : raw) {
            const usize at = data.size();
            data.resize(at + sizeof(u64));
            std::memcpy(data.data() + at, &value, sizeof(value));
        }
        return std::pair<u64, u64>{start, (functions.size() + raw.size()) * sizeof(u64)};
    };
    const auto preinitArray = addArray(preinitFunctions, {});
    const auto initArray = addArray(initFunctions, spec.rawInit);
    const auto finiArray = addArray(finiFunctions, {});
    if (data.empty()) {
        data.resize(arrays - gotSlot);
    }

    std::vector<std::pair<i64, u64>> tags = spec.extraTags;
    if (preinitArray.second != 0) {
        tags.push_back({dynPreinitArray, preinitArray.first});
        tags.push_back({dynPreinitArraySize, preinitArray.second});
    }
    if (initArray.second != 0) {
        tags.push_back({dynInitArray, initArray.first});
        tags.push_back({dynInitArraySize, initArray.second});
    }
    if (finiArray.second != 0) {
        tags.push_back({dynFiniArray, finiArray.first});
        tags.push_back({dynFiniArraySize, finiArray.second});
    }
    if (dtInitFunction) {
        tags.push_back({dynInit, *dtInitFunction});
    }
    if (dtFiniFunction) {
        tags.push_back({dynFini, *dtFiniFunction});
    }

    return ElfBuilder{}
        .type(typeSharedObject)
        .entry(0)
        .segment({.vaddr = 0, .bytes = code})
        .segment({.flags = flagRead | flagWrite, .vaddr = gotSlot, .bytes = data})
        .dynamic(0x20000, std::move(relocations), std::move(tags))
        .symbols({{.name = spec.importName}})
        .needed(spec.needed)
        .build();
}

} // namespace zenith::test
