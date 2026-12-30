#include "directory_test.hpp"
#include "engine/vpk.hpp"
#include "utility.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

using namespace source_dsp;
using namespace std::string_view_literals;

namespace
{

constexpr std::uint16_t IN_DIRECTORY = 0x7FFF;

template <class T>
void append(std::string &bytes, T value)
{
    bytes.append((const char *)&value, sizeof(value));
}

// A package with only `scripts/sound.txt`, which starts with `preload` and goes on with `size` bytes from the start of `archive`.
auto make_package(std::string_view preload, std::uint16_t archive, std::uint32_t size)
{
    // Extension, folder and name, each with a zero at the end.
    std::string tree{"txt\0scripts\0sound\0"sv};
    append(tree, (std::uint32_t)0);
    append(tree, (std::uint16_t)preload.size());
    append(tree, archive);
    append(tree, (std::uint32_t)0);
    append(tree, size);
    append(tree, (std::uint16_t)0xFFFF);
    tree += preload;

    // No more names, folders or extensions.
    tree.append(3, '\0');

    std::string package{};
    append(package, (std::uint32_t)0x55AA1234);
    append(package, (std::uint32_t)1);
    append(package, (std::uint32_t)tree.size());

    return package + tree;
}

class VpkTest : public DirectoryTest
{
protected:
    auto read(std::string_view name, std::string_view contents) const
    {
        auto path = m_directory / name;
        EXPECT_TRUE(write_file(path, contents));

        return Vpk::open(path).and_then([](auto &&vpk) { return vpk.read("scripts/sound.txt"); });
    }
};

TEST_F(VpkTest, ReadsFilesFromBothPlaces)
{
    auto stored = read("stored_dir.vpk", make_package("one ", IN_DIRECTORY, 3) + "two");
    ASSERT_TRUE(stored) << stored.error();
    EXPECT_EQ(stored.value(), "one two");

    ASSERT_TRUE(write_file(m_directory / "split_002.vpk", "three"));
    auto split = read("split_dir.vpk", make_package("", 2, 5));
    ASSERT_TRUE(split) << split.error();
    EXPECT_EQ(split.value(), "three");
}

// Only `name_dir.vpk` says where the other archives are. A very short name used to throw.
TEST_F(VpkTest, RefusesOtherArchivesWithoutADirectoryName)
{
    for (auto &&name : {"ab.vpk", "dir.vpk", "sounds.vpk"})
    {
        EXPECT_FALSE(read(name, make_package("", 2, 5))) << name;
        EXPECT_TRUE(read(name, make_package("whole", IN_DIRECTORY, 0))) << name;
    }
}

TEST_F(VpkTest, SurvivesDamagedPackages)
{
    auto package = make_package("one ", IN_DIRECTORY, 3) + "two";
    for (std::size_t i{}; i < package.size(); ++i)
    {
        EXPECT_FALSE(read("cut_dir.vpk", std::string_view{package}.substr(0, i))) << i;

        // It doesn't matter what this reads, only that it doesn't crash.
        auto damaged = package;
        damaged[i]   = (char)0xFF;
        (void)read("damaged_dir.vpk", damaged);
    }
}

} // namespace
