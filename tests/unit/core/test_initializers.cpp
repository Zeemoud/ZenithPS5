// SPDX-License-Identifier: GPL-2.0-only
#include "common/log.hpp"
#include "core/program.hpp"
#include "cpu/guest_call.hpp"
#include "cpu/guest_stack.hpp"
#include "init_module_builder.hpp"

#include <gtest/gtest.h>
#include <map>
#include <string>
#include <vector>

using namespace zenith;
using test::buildInitModule;
using test::InitModuleSpec;

namespace {

constexpr GuestAddr importsBase = 0x2000'0000'0000ULL;
constexpr GuestAddr programBase = 0x2000'0100'0000ULL;
constexpr GuestAddr stackBase = 0x2000'0200'0000ULL;

// What the functions call: records the id they were given.
std::vector<u64> recorded;

u64 hostRecord(u64 id, u64, u64, u64, u64, u64) noexcept {
    recorded.push_back(id);
    return 0;
}

} // namespace

class InitializersTest : public ::testing::Test {
protected:
    void SetUp() override {
        log::setLevel(log::Level::Off);
        recorded.clear();
    }
    void TearDown() override { log::setLevel(log::Level::Info); }

    // Loads the program (with the libraries in `libraries`), then runs its initialization functions and, after
    // them, its finalization functions. Returns what they recorded, initializers first.
    struct Ran {
        std::vector<u64> initialized;
        std::vector<u64> finalized;
    };

    Result<Ran> run(const InitModuleSpec& program, const std::map<std::string, InitModuleSpec>& libraries = {}) {
        auto imports = core::ImportTable::create(space, importsBase);
        if (!imports.ok()) {
            return makeError("{}", imports.error());
        }
        imports.value().addFunction("libhost.so", "record", hostRecord);

        core::ProgramOptions options;
        options.imageBase = programBase;
        options.libraries = [&libraries](std::string_view name) -> Result<std::vector<u8>> {
            const auto found = libraries.find(std::string(name));
            if (found == libraries.end()) {
                return makeError("no such file");
            }
            return buildInitModule(found->second);
        };

        const auto bytes = buildInitModule(program);
        const auto elf = loader::ElfFile::parse(bytes);
        if (!elf.ok()) {
            return makeError("{}", elf.error());
        }
        const auto loaded = core::loadProgram(elf.value(), bytes, space, imports.value(), "program", options);
        if (!loaded.ok()) {
            return makeError("{}", loaded.error());
        }
        auto stack = cpu::GuestStack::create(space, stackBase, 256 * KiB, "stack");
        if (!stack.ok()) {
            return makeError("{}", stack.error());
        }

        Ran ran;
        const auto initializers = core::initializationFunctions(loaded.value());
        if (!initializers.ok()) {
            return makeError("{}", initializers.error());
        }
        for (const GuestAddr function : initializers.value()) {
            static_cast<void>(cpu::callGuest(function, stack.value(), {0, 0, 0}));
        }
        ran.initialized = recorded;
        recorded.clear();

        const auto finalizers = core::finalizationFunctions(loaded.value());
        if (!finalizers.ok()) {
            return makeError("{}", finalizers.error());
        }
        for (const GuestAddr function : finalizers.value()) {
            static_cast<void>(cpu::callGuest(function, stack.value(), {0, 0, 0}));
        }
        ran.finalized = recorded;
        return ran;
    }

    memory::AddressSpace space;
};

using Ids = std::vector<u64>;

TEST_F(InitializersTest, TheFunctionsOfTheInitArrayRunInOrder) {
    const auto ran = run({.init = {1, 2, 3}});

    ASSERT_TRUE(ran.ok()) << ran.error();
    EXPECT_EQ(ran.value().initialized, (Ids{1, 2, 3}));
    EXPECT_TRUE(ran.value().finalized.empty());
}

TEST_F(InitializersTest, DtInitRunsBeforeTheInitArray) {
    const auto ran = run({.init = {1, 2}, .dtInit = 9});

    ASSERT_TRUE(ran.ok()) << ran.error();
    EXPECT_EQ(ran.value().initialized, (Ids{9, 1, 2}));
}

TEST_F(InitializersTest, TheFiniArrayRunsBackwardsThenDtFini) {
    const auto ran = run({.fini = {1, 2, 3}, .dtFini = 9});

    ASSERT_TRUE(ran.ok()) << ran.error();
    EXPECT_EQ(ran.value().finalized, (Ids{3, 2, 1, 9}));
}

TEST_F(InitializersTest, NullAndAllOnesEntriesAreSkipped) {
    const auto ran = run({.init = {5}, .rawInit = {0, ~0ULL}});

    ASSERT_TRUE(ran.ok()) << ran.error();
    EXPECT_EQ(ran.value().initialized, (Ids{5}));
}

TEST_F(InitializersTest, ThePreinitArrayRunsFirstAndOnlyForTheProgram) {
    const auto ran = run({.preinit = {2}, .init = {3}, .needed = {"libhost.so", "liba.so"}},
                         {{"liba.so", {.preinit = {1}, .init = {4}}}});

    ASSERT_TRUE(ran.ok()) << ran.error();
    // The library's initializer first (it is a dependency); its preinit array is ignored; then the program's own.
    EXPECT_EQ(ran.value().initialized, (Ids{4, 2, 3}));
}

TEST_F(InitializersTest, ALibraryInitializesBeforeTheProgramThatNeedsIt) {
    const auto ran = run({.init = {20}, .fini = {21}, .needed = {"libhost.so", "liba.so"}},
                         {{"liba.so", {.init = {10}, .fini = {11}}}});

    ASSERT_TRUE(ran.ok()) << ran.error();
    EXPECT_EQ(ran.value().initialized, (Ids{10, 20}));
    EXPECT_EQ(ran.value().finalized, (Ids{21, 11})); // the program finishes first, then the library
}

TEST_F(InitializersTest, DependenciesGoFirstAcrossSeveralLevels) {
    const auto ran = run({.init = {30}, .fini = {31}, .needed = {"libhost.so", "liba.so"}},
                         {{"liba.so", {.init = {20}, .fini = {21}, .needed = {"libhost.so", "libb.so"}}},
                          {"libb.so", {.init = {10}, .fini = {11}}}});

    ASSERT_TRUE(ran.ok()) << ran.error();
    EXPECT_EQ(ran.value().initialized, (Ids{10, 20, 30}));
    EXPECT_EQ(ran.value().finalized, (Ids{31, 21, 11}));
}

TEST_F(InitializersTest, ASharedLibraryInitializesOnceAndBeforeEveryoneWhoNeedsIt) {
    // The program needs liba.so and libb.so, and liba.so needs libb.so too.
    const auto ran =
        run({.init = {30}, .needed = {"libhost.so", "liba.so", "libb.so"}},
            {{"liba.so", {.init = {20}, .needed = {"libhost.so", "libb.so"}}}, {"libb.so", {.init = {10}}}});

    ASSERT_TRUE(ran.ok()) << ran.error();
    EXPECT_EQ(ran.value().initialized, (Ids{10, 20, 30}));
}

TEST_F(InitializersTest, AnArrayOutsideTheImageIsRefused) {
    const auto ran = run({.extraTags = {{loader::elf::dynInitArray, 0x900000}, {loader::elf::dynInitArraySize, 8}}});

    ASSERT_FALSE(ran.ok());
    EXPECT_NE(ran.error().find("outside the image"), std::string::npos);
}

TEST_F(InitializersTest, AModuleWithoutInitializationHasNone) {
    const auto ran = run({});

    ASSERT_TRUE(ran.ok()) << ran.error();
    EXPECT_TRUE(ran.value().initialized.empty());
    EXPECT_TRUE(ran.value().finalized.empty());
}

TEST_F(InitializersTest, AnArraySizeThatIsNotAMultipleOfEightIsRefused) {
    const auto bytes =
        buildInitModule({.extraTags = {{loader::elf::dynInitArray, 0x10010}, {loader::elf::dynInitArraySize, 12}}});

    EXPECT_FALSE(loader::ElfFile::parse(bytes).ok());
}
