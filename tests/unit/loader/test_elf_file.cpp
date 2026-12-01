// SPDX-License-Identifier: GPL-2.0-only
#include "elf_builder.hpp"
#include "loader/elf/elf_file.hpp"

#include <cstring>
#include <gtest/gtest.h>
#include <string>
#include <utility>
#include <vector>

using namespace zenith;
using test::ElfBuilder;
using test::SegmentSpec;

namespace {

// Offsets inside the ELF64 header, used to corrupt a valid file.
constexpr usize offsetIdentClass = 4;
constexpr usize offsetIdentData = 5;
constexpr usize offsetType = 16;
constexpr usize offsetMachine = 18;
constexpr usize offsetPhoff = 32;
constexpr usize offsetPhentsize = 54;
constexpr usize offsetPhnum = 56;

template <class T> void poke(std::vector<u8>& bytes, usize offset, T value) {
    std::memcpy(bytes.data() + offset, &value, sizeof(value));
}

std::vector<u8> validFile() {
    return ElfBuilder{}
        .entry(0x10000)
        .segment({.vaddr = 0x10000, .bytes = {0x90, 0x90, 0xC3}})
        .segment({.flags = loader::elf::flagRead | loader::elf::flagWrite, .vaddr = 0x20000, .bytes = {1, 2, 3, 4}})
        .build();
}

} // namespace

TEST(ElfFile, ParsesAValidFile) {
    const auto bytes = validFile();

    const auto elf = loader::ElfFile::parse(bytes);

    ASSERT_TRUE(elf.ok()) << elf.error();
    EXPECT_EQ(elf.value().entry(), 0x10000U);
    ASSERT_EQ(elf.value().programHeaders().size(), 2U);
    EXPECT_EQ(elf.value().programHeaders()[1].vaddr, 0x20000U);
    EXPECT_EQ(elf.value().programHeaders()[1].filesz, 4U);
}

TEST(ElfFile, RejectsAFileThatIsTooSmall) {
    const std::vector<u8> bytes(10, 0);

    EXPECT_FALSE(loader::ElfFile::parse(bytes).ok());
}

TEST(ElfFile, RejectsABadMagic) {
    auto bytes = validFile();
    bytes[1] = 'X';

    const auto elf = loader::ElfFile::parse(bytes);

    ASSERT_FALSE(elf.ok());
    EXPECT_NE(elf.error().find("magic"), std::string::npos);
}

TEST(ElfFile, RejectsA32BitFile) {
    auto bytes = validFile();
    bytes[offsetIdentClass] = 1;

    EXPECT_FALSE(loader::ElfFile::parse(bytes).ok());
}

TEST(ElfFile, RejectsABigEndianFile) {
    auto bytes = validFile();
    bytes[offsetIdentData] = 2;

    EXPECT_FALSE(loader::ElfFile::parse(bytes).ok());
}

TEST(ElfFile, RejectsAnotherMachine) {
    auto bytes = validFile();
    poke<u16>(bytes, offsetMachine, 183); // AArch64

    const auto elf = loader::ElfFile::parse(bytes);

    ASSERT_FALSE(elf.ok());
    EXPECT_NE(elf.error().find("machine"), std::string::npos);
}

TEST(ElfFile, RejectsRelocatableObjects) {
    auto bytes = validFile();
    poke<u16>(bytes, offsetType, 1); // ET_REL

    EXPECT_FALSE(loader::ElfFile::parse(bytes).ok());
}

TEST(ElfFile, RejectsAWrongProgramHeaderSize) {
    auto bytes = validFile();
    poke<u16>(bytes, offsetPhentsize, 32);

    EXPECT_FALSE(loader::ElfFile::parse(bytes).ok());
}

TEST(ElfFile, RejectsAnEmptyProgramHeaderTable) {
    auto bytes = validFile();
    poke<u16>(bytes, offsetPhnum, 0);

    EXPECT_FALSE(loader::ElfFile::parse(bytes).ok());
}

TEST(ElfFile, RejectsAProgramHeaderTableOutsideTheFile) {
    auto bytes = validFile();
    poke<u64>(bytes, offsetPhoff, ~0ULL - 8);

    EXPECT_FALSE(loader::ElfFile::parse(bytes).ok());
}

TEST(ElfFile, RejectsSegmentDataOutsideTheFile) {
    auto bytes = validFile();
    bytes.resize(bytes.size() - 16);

    const auto elf = loader::ElfFile::parse(bytes);

    ASSERT_FALSE(elf.ok());
    EXPECT_NE(elf.error().find("outside the file"), std::string::npos);
}

TEST(ElfFile, RejectsAFileSizeLargerThanTheMemorySize) {
    const auto bytes =
        ElfBuilder{}.entry(0x10000).segment({.vaddr = 0x10000, .bytes = std::vector<u8>(16, 0), .memsize = 4}).build();

    EXPECT_FALSE(loader::ElfFile::parse(bytes).ok());
}

TEST(ElfFile, IgnoresNonLoadSegmentsWhenValidating) {
    const auto bytes = ElfBuilder{}
                           .entry(0x10000)
                           .segment({.vaddr = 0x10000, .bytes = {0xC3}})
                           .segment({.type = 4, .flags = 4, .vaddr = 0, .bytes = {}, .memsize = 0})
                           .build();

    const auto elf = loader::ElfFile::parse(bytes);

    ASSERT_TRUE(elf.ok()) << elf.error();
    EXPECT_EQ(elf.value().programHeaders().size(), 2U);
}

namespace {

std::vector<u8> positionIndependentFile(std::vector<std::pair<i64, u64>> extraTags = {}) {
    return ElfBuilder{}
        .type(loader::elf::typeSharedObject)
        .segment({.vaddr = 0, .bytes = {0xC3}})
        .dynamic(0x10000, {{.offset = 0x20000, .addend = 0x10}}, std::move(extraTags))
        .build();
}

} // namespace

TEST(ElfFile, ParsesAPositionIndependentFile) {
    const auto bytes = positionIndependentFile();

    const auto elf = loader::ElfFile::parse(bytes);

    ASSERT_TRUE(elf.ok()) << elf.error();
    EXPECT_EQ(elf.value().type(), loader::elf::typeSharedObject);
    EXPECT_EQ(elf.value().dynamic().rela, 0x10000U + 4 * sizeof(loader::elf::Dyn)); // right after the section
    EXPECT_EQ(elf.value().dynamic().relaSize, sizeof(loader::elf::Rela));
    EXPECT_TRUE(elf.value().dynamic().needed.empty());
    EXPECT_FALSE(elf.value().dynamic().hasPackedRelocations);
}

TEST(ElfFile, FixedAddressFilesHaveNoDynamicInfo) {
    const auto bytes = validFile();

    const auto elf = loader::ElfFile::parse(bytes);

    ASSERT_TRUE(elf.ok());
    EXPECT_EQ(elf.value().type(), loader::elf::typeExecutable);
    EXPECT_EQ(elf.value().dynamic().relaSize, 0U);
}

TEST(ElfFile, ReportsSharedLibraryDependencies) {
    const auto bytes = positionIndependentFile({{loader::elf::dynNeeded, 1}});

    const auto elf = loader::ElfFile::parse(bytes);

    ASSERT_TRUE(elf.ok()) << elf.error();
    EXPECT_EQ(elf.value().dynamic().needed.size(), 1U);
}

TEST(ElfFile, ReportsPackedRelocations) {
    const auto bytes = positionIndependentFile({{loader::elf::dynRelr, 0x10000}});

    const auto elf = loader::ElfFile::parse(bytes);

    ASSERT_TRUE(elf.ok()) << elf.error();
    EXPECT_TRUE(elf.value().dynamic().hasPackedRelocations);
}

TEST(ElfFile, RejectsAWrongRelocationEntrySize) {
    const auto bytes = positionIndependentFile({{loader::elf::dynRelaEntry, 16}});

    EXPECT_FALSE(loader::ElfFile::parse(bytes).ok());
}

TEST(ElfFile, ReadsTheSymbolAndStringTables) {
    const auto bytes = ElfBuilder{}
                           .type(loader::elf::typeSharedObject)
                           .segment({.vaddr = 0, .bytes = {0xC3}})
                           .dynamic(0x10000, {})
                           .symbols({{.name = "alpha"}})
                           .needed({"libx.so"})
                           .build();

    const auto elf = loader::ElfFile::parse(bytes);

    ASSERT_TRUE(elf.ok()) << elf.error();
    EXPECT_NE(elf.value().dynamic().symtab, 0U);
    EXPECT_NE(elf.value().dynamic().strtab, 0U);
    EXPECT_GT(elf.value().dynamic().strSize, 0U);
    EXPECT_EQ(elf.value().dynamic().needed.size(), 1U);
}

TEST(ElfFile, RejectsAWrongSymbolEntrySize) {
    const auto bytes = positionIndependentFile({{loader::elf::dynSymEntry, 16}});

    EXPECT_FALSE(loader::ElfFile::parse(bytes).ok());
}

namespace {

constexpr u64 dataVaddr = 0x20000;

SegmentSpec tlsSpec(u64 vaddr, std::vector<u8> bytes, u64 memsize, u64 align) {
    return {.type = loader::elf::segmentTls,
            .flags = loader::elf::flagRead,
            .vaddr = vaddr,
            .bytes = std::move(bytes),
            .memsize = memsize,
            .align = align};
}

// A file whose data segment (at dataVaddr, 4 bytes) holds the thread-local template given.
std::vector<u8> fileWithTls(const SegmentSpec& tls) {
    return ElfBuilder{}
        .entry(0x10000)
        .segment({.vaddr = 0x10000, .bytes = {0xC3}})
        .segment({.flags = loader::elf::flagRead | loader::elf::flagWrite, .vaddr = dataVaddr, .bytes = {1, 2, 3, 4}})
        .segment(tls)
        .build();
}

} // namespace

TEST(ElfFileTls, AFileWithoutThreadLocalStorageHasNoTlsSegment) {
    const auto bytes = validFile();

    const auto elf = loader::ElfFile::parse(bytes);

    ASSERT_TRUE(elf.ok());
    EXPECT_FALSE(elf.value().tlsSegment().has_value());
}

TEST(ElfFileTls, ParsesTheTlsSegment) {
    const auto bytes = fileWithTls(tlsSpec(dataVaddr, {1, 2, 3, 4}, 12, 8));

    const auto elf = loader::ElfFile::parse(bytes);

    ASSERT_TRUE(elf.ok()) << elf.error();
    ASSERT_TRUE(elf.value().tlsSegment().has_value());
    EXPECT_EQ(elf.value().tlsSegment()->vaddr, dataVaddr);
    EXPECT_EQ(elf.value().tlsSegment()->filesz, 4U);
    EXPECT_EQ(elf.value().tlsSegment()->memsz, 12U);
    EXPECT_EQ(elf.value().tlsSegment()->align, 8U);
}

TEST(ElfFileTls, ATlsSegmentOfOnlyZeroedDataNeedsNoFileData) {
    const auto bytes = fileWithTls(tlsSpec(0, {}, 64, 16)); // .tbss only: its address is irrelevant

    const auto elf = loader::ElfFile::parse(bytes);

    ASSERT_TRUE(elf.ok()) << elf.error();
    EXPECT_TRUE(elf.value().tlsSegment().has_value());
}

TEST(ElfFileTls, AnAlignmentOfZeroOrOneMeansNone) {
    EXPECT_TRUE(loader::ElfFile::parse(fileWithTls(tlsSpec(dataVaddr, {1}, 4, 0))).ok());
    EXPECT_TRUE(loader::ElfFile::parse(fileWithTls(tlsSpec(dataVaddr, {1}, 4, 1))).ok());
}

TEST(ElfFileTls, RejectsMoreFileDataThanMemory) {
    const auto bytes = fileWithTls(tlsSpec(dataVaddr, {1, 2, 3, 4}, 2, 8));

    EXPECT_FALSE(loader::ElfFile::parse(bytes).ok());
}

TEST(ElfFileTls, RejectsAnAlignmentThatIsNotAPowerOfTwo) {
    EXPECT_FALSE(loader::ElfFile::parse(fileWithTls(tlsSpec(dataVaddr, {1}, 4, 24))).ok());
}

TEST(ElfFileTls, RejectsAnAlignmentBeyondAGuestPage) {
    EXPECT_FALSE(loader::ElfFile::parse(fileWithTls(tlsSpec(dataVaddr, {1}, 4, 0x8000))).ok());
}

TEST(ElfFileTls, RejectsATemplateThatIsTooLarge) {
    EXPECT_FALSE(loader::ElfFile::parse(fileWithTls(tlsSpec(dataVaddr, {1}, 64 * MiB, 8))).ok());
}

TEST(ElfFileTls, RejectsInitializedDataOutsideEverySegment) {
    EXPECT_FALSE(loader::ElfFile::parse(fileWithTls(tlsSpec(0x90000, {1, 2}, 4, 8))).ok());
}

TEST(ElfFileTls, RejectsInitializedDataThatRunsPastItsSegment) {
    // The data segment holds 4 bytes; the template claims 4 bytes starting at its last byte.
    EXPECT_FALSE(loader::ElfFile::parse(fileWithTls(tlsSpec(dataVaddr + 3, {1, 2, 3, 4}, 8, 8))).ok());
}

TEST(ElfFileTls, RejectsTwoTlsSegments) {
    const auto bytes =
        ElfBuilder{}
            .entry(0x10000)
            .segment({.vaddr = 0x10000, .bytes = {0xC3}})
            .segment(
                {.flags = loader::elf::flagRead | loader::elf::flagWrite, .vaddr = dataVaddr, .bytes = {1, 2, 3, 4}})
            .segment(tlsSpec(dataVaddr, {1}, 4, 8))
            .segment(tlsSpec(dataVaddr, {1}, 4, 8))
            .build();

    EXPECT_FALSE(loader::ElfFile::parse(bytes).ok());
}
