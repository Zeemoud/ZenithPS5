// SPDX-License-Identifier: GPL-2.0-only
#include "loader/elf/elf_file.hpp"

#include <algorithm>
#include <cstring>

namespace zenith::loader {
namespace {

constexpr u16 maxProgramHeaders = 256;

// True if [offset, offset + size) lies inside a buffer of `total` bytes (overflow-safe).
constexpr bool fitsIn(u64 offset, u64 size, u64 total) {
    return offset <= total && size <= total - offset;
}

// The thread-local storage of one thread is copied from the image and zero-extended, so the template is bounded.
constexpr u64 maxTlsSize = 16 * MiB;
constexpr u64 maxTlsAlignment = 16 * KiB; // one guest page

// Checks a PT_TLS segment: sizes, alignment, and that the initialized part (.tdata) is in the image.
Status checkTlsSegment(const std::vector<elf::ProgramHeader>& headers, const elf::ProgramHeader& tls, usize index) {
    if (tls.filesz > tls.memsz) {
        return makeError("segment {}: PT_TLS file size {:#x} is larger than memory size {:#x}", index, tls.filesz,
                         tls.memsz);
    }
    if (tls.memsz > maxTlsSize) {
        return makeError("segment {}: PT_TLS of {:#x} bytes is larger than the supported {:#x}", index, tls.memsz,
                         maxTlsSize);
    }
    const u64 alignment = tls.align == 0 ? 1 : tls.align;
    if ((alignment & (alignment - 1)) != 0 || alignment > maxTlsAlignment) {
        return makeError("segment {}: PT_TLS alignment {:#x} is not a power of two up to {:#x}", index, tls.align,
                         maxTlsAlignment);
    }
    if (tls.filesz == 0) {
        return success();
    }
    for (const elf::ProgramHeader& load : headers) {
        if (load.type == elf::segmentLoad && tls.vaddr >= load.vaddr && tls.vaddr - load.vaddr <= load.filesz &&
            tls.filesz <= load.filesz - (tls.vaddr - load.vaddr)) {
            return success();
        }
    }
    return makeError("segment {}: the initialized thread-local data is not inside a loadable segment", index);
}

// Reads the entries of the dynamic section, up to DT_NULL.
Result<DynamicInfo> parseDynamic(std::span<const u8> data, const elf::ProgramHeader& ph) {
    if (!fitsIn(ph.offset, ph.filesz, data.size())) {
        return makeError("the dynamic section is outside the file");
    }

    DynamicInfo info;
    const u64 count = ph.filesz / sizeof(elf::Dyn);
    for (u64 i = 0; i < count; ++i) {
        elf::Dyn entry;
        std::memcpy(&entry, data.data() + ph.offset + i * sizeof(elf::Dyn), sizeof(entry));
        if (entry.tag == elf::dynNull) {
            break;
        }

        switch (entry.tag) {
        case elf::dynRela:
            info.rela = entry.value;
            break;
        case elf::dynRelaSize:
            info.relaSize = entry.value;
            break;
        case elf::dynRelaEntry:
            if (entry.value != sizeof(elf::Rela)) {
                return makeError("unexpected relocation entry size {}", entry.value);
            }
            break;
        case elf::dynJmpRel:
            info.jmpRel = entry.value;
            break;
        case elf::dynPltRelSize:
            info.pltRelSize = entry.value;
            break;
        case elf::dynInit:
            info.init = entry.value;
            break;
        case elf::dynFini:
            info.fini = entry.value;
            break;
        case elf::dynInitArray:
            info.initArray = entry.value;
            break;
        case elf::dynInitArraySize:
            info.initArraySize = entry.value;
            break;
        case elf::dynFiniArray:
            info.finiArray = entry.value;
            break;
        case elf::dynFiniArraySize:
            info.finiArraySize = entry.value;
            break;
        case elf::dynPreinitArray:
            info.preinitArray = entry.value;
            break;
        case elf::dynPreinitArraySize:
            info.preinitArraySize = entry.value;
            break;
        case elf::dynNeeded:
            info.needed.push_back(entry.value);
            break;
        case elf::dynHash:
            info.hash = entry.value;
            break;
        case elf::dynGnuHash:
            info.gnuHash = entry.value;
            break;
        case elf::dynSymtab:
            info.symtab = entry.value;
            break;
        case elf::dynStrtab:
            info.strtab = entry.value;
            break;
        case elf::dynStrSize:
            info.strSize = entry.value;
            break;
        case elf::dynSymEntry:
            if (entry.value != sizeof(elf::Sym)) {
                return makeError("unexpected symbol entry size {}", entry.value);
            }
            break;
        case elf::dynRelr:
        case elf::dynRelrSize:
            info.hasPackedRelocations = true;
            break;
        default:
            break;
        }
    }

    for (const u64 size : {info.initArraySize, info.finiArraySize, info.preinitArraySize}) {
        if (size % sizeof(u64) != 0) {
            return makeError("the size of an initialization array is not a multiple of {}", sizeof(u64));
        }
    }
    if (info.relaSize % sizeof(elf::Rela) != 0 || info.pltRelSize % sizeof(elf::Rela) != 0) {
        return makeError("a relocation table size is not a multiple of the entry size");
    }
    return info;
}

} // namespace

Result<ElfFile> ElfFile::parse(std::span<const u8> data) {
    if (data.size() < sizeof(elf::Header)) {
        return makeError("file too small for an ELF header ({} bytes)", data.size());
    }

    elf::Header header;
    std::memcpy(&header, data.data(), sizeof(header));

    if (!std::equal(elf::magic.begin(), elf::magic.end(), header.ident.begin())) {
        return makeError("not an ELF file (bad magic)");
    }
    if (header.ident[elf::identClass] != elf::classElf64) {
        return makeError("not a 64-bit ELF file");
    }
    if (header.ident[elf::identData] != elf::dataLittleEndian) {
        return makeError("not a little-endian ELF file");
    }
    if (header.ident[elf::identVersion] != elf::currentVersion || header.version != elf::currentVersion) {
        return makeError("unsupported ELF version");
    }
    if (header.machine != elf::machineX86_64) {
        return makeError("unsupported machine {:#x} (expected x86-64)", header.machine);
    }
    if (header.type != elf::typeExecutable && header.type != elf::typeSharedObject) {
        return makeError("unsupported ELF type {:#x} (only ET_EXEC and ET_DYN are supported)", header.type);
    }
    if (header.phentsize != sizeof(elf::ProgramHeader)) {
        return makeError("unexpected program header size {}", header.phentsize);
    }
    if (header.phnum == 0 || header.phnum > maxProgramHeaders) {
        return makeError("invalid program header count {}", header.phnum);
    }

    const u64 tableSize = static_cast<u64>(header.phnum) * header.phentsize;
    if (!fitsIn(header.phoff, tableSize, data.size())) {
        return makeError("program header table is outside the file");
    }

    ElfFile file;
    file.type_ = header.type;
    file.entry_ = header.entry;
    file.programHeaders_.resize(header.phnum);
    std::memcpy(file.programHeaders_.data(), data.data() + header.phoff, tableSize);

    for (usize i = 0; i < file.programHeaders_.size(); ++i) {
        const elf::ProgramHeader& ph = file.programHeaders_[i];
        if (ph.type != elf::segmentLoad) {
            continue;
        }
        if (ph.filesz > ph.memsz) {
            return makeError("segment {}: file size {:#x} is larger than memory size {:#x}", i, ph.filesz, ph.memsz);
        }
        if (!fitsIn(ph.offset, ph.filesz, data.size())) {
            return makeError("segment {}: data is outside the file", i);
        }
        if (ph.vaddr + ph.memsz < ph.vaddr) {
            return makeError("segment {}: address range overflows", i);
        }
    }

    for (usize i = 0; i < file.programHeaders_.size(); ++i) {
        const elf::ProgramHeader& ph = file.programHeaders_[i];
        if (ph.type != elf::segmentTls) {
            continue;
        }
        if (file.tlsSegment_.has_value()) {
            return makeError("segment {}: there is more than one PT_TLS segment", i);
        }
        const auto tls = checkTlsSegment(file.programHeaders_, ph, i);
        if (!tls.ok()) {
            return makeError("{}", tls.error());
        }
        file.tlsSegment_ = ph;
    }

    if (header.type == elf::typeSharedObject) {
        for (const elf::ProgramHeader& ph : file.programHeaders_) {
            if (ph.type == elf::segmentDynamic) {
                const auto dynamic = parseDynamic(data, ph);
                if (!dynamic.ok()) {
                    return makeError("{}", dynamic.error());
                }
                file.dynamic_ = dynamic.value();
                break;
            }
        }
    }

    return file;
}

} // namespace zenith::loader
