#include "utility.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>

#ifdef _WIN32
#include <Windows.h>
#endif

using namespace source_dsp;
using namespace std::string_literals;
using namespace std::string_view_literals;

namespace
{

class ReadFileTest : public testing::Test
{
protected:
    void SetUp() override
    {
        // Every test runs in its own process, and they can run at the same time.
        m_directory =
            std::filesystem::temp_directory_path() / "source-dsp-read-file-test" / testing::UnitTest::GetInstance()->current_test_info()->name();
        std::filesystem::create_directories(m_directory);
        m_path = m_directory / "file.bin";
    }

    void TearDown() override
    {
        std::error_code error{};
        std::filesystem::remove_all(m_directory, error);
    }

    void write(std::string_view contents) const { std::ofstream{m_path, std::ios::binary}.write(contents.data(), (std::streamsize)contents.size()); }

    std::filesystem::path m_directory{};
    std::filesystem::path m_path{};
};

TEST(TextTest, ConvertsAnyTextToAnyOther)
{
    // These take one, two, three and four bytes. The last one is also two characters in UTF-16.
    std::tuple texts{
        "a\u00E9\u65E5\U0001F600"s,
        u8"a\u00E9\u65E5\U0001F600"s,
        u"a\u00E9\u65E5\U0001F600"s,
        U"a\u00E9\u65E5\U0001F600"s,
        L"a\u00E9\u65E5\U0001F600"s
    };

    auto convert_to_all = [&](auto &&from)
    {
        auto check = [&]<class String>(const String &expected)
        {
            EXPECT_TRUE(convert_text<String>(from) == expected);
            EXPECT_TRUE(convert_text<String>(from.c_str()) == expected);
            EXPECT_TRUE(convert_text<String>(std::basic_string_view{from}.substr(0, 0)).empty());
        };
        std::apply([&](auto &&...expected) { (check(expected), ...); }, texts);
    };
    std::apply([&](auto &&...from) { (convert_to_all(from), ...); }, texts);
}

TEST(TextTest, ReplacesWhatIsNotValid)
{
    // UTF-8 never has this byte.
    std::string bytes = "a?b";
    bytes[1]          = (char)0xFF;
    EXPECT_EQ(convert_text<std::u16string>(bytes), u"a\uFFFDb");
    EXPECT_EQ(convert_text<std::u32string>(bytes), U"a\uFFFDb");

    // Half of a pair.
    std::u16string half = u"a?b";
    half[1]             = 0xD83D;
    EXPECT_EQ(convert_text<std::string>(half), "a\uFFFDb");
    EXPECT_EQ(convert_text<std::u32string>(half), U"a\uFFFDb");

    // Past the last character that exists, and long enough that the sound parts around it are converted in blocks.
    std::u32string big(200, U'\u65E5');
    big[100] = 0x110000;
    std::u16string expected(200, u'\u65E5');
    expected[100] = u'\uFFFD';
    EXPECT_EQ(convert_text<std::u16string>(big), expected);
    EXPECT_EQ(convert_text<std::string>(big), convert_text<std::string>(expected));

    // The same with half of a pair.
    auto long_half = expected;
    long_half[100] = 0xD83D;
    big[100]       = U'\uFFFD';
    EXPECT_EQ(convert_text<std::u32string>(long_half), big);
    EXPECT_EQ(convert_text<std::string>(long_half), convert_text<std::string>(expected));
}

TEST(TextTest, CutsBetweenCharacters)
{
    // Both have room for half of the last character.
    std::array<char, 4> utf8{};
    copy_text("a\u65E5", utf8);
    EXPECT_STREQ(utf8.data(), "a");

    std::array<char16_t, 3> utf16{};
    copy_text(u"a\U0001F600", utf16);
    EXPECT_EQ(std::u16string_view{utf16.data()}, u"a");

    copy_text("abc", utf8);
    EXPECT_STREQ(utf8.data(), "abc");

    // From one kind to another, into a normal array.
    char16_t array[3]{};
    copy_text("\u65E5\U0001F600", array);
    EXPECT_EQ(std::u16string_view{array}, u"\u65E5");
}

TEST(ByteReaderTest, StaysEmptyAfterTheEnd)
{
    ByteReader reader{std::string_view{"\x01\x02text\0ab", 9}};
    EXPECT_EQ(reader.read<std::uint16_t>(), 0x0201);
    EXPECT_EQ(reader.read_text(), "text");
    EXPECT_TRUE(reader.is_valid());

    // Two bytes are left. They'd fit the last read, but not after the one before it failed.
    EXPECT_EQ(reader.read<std::uint32_t>(), 0u);
    EXPECT_FALSE(reader.is_valid());
    EXPECT_EQ(reader.read_bytes(2), "");

    ByteReader unfinished{"no terminator"};
    EXPECT_EQ(unfinished.read_text(), "");
    EXPECT_FALSE(unfinished.is_valid());
}

TEST_F(ReadFileTest, ReadsTheWholeFileOrAPart)
{
    // Text mode would change the line ending and stop at the 0x1A.
    constexpr std::string_view CONTENTS = "one\r\n\0\x1Atwo"sv;
    write(CONTENTS);
    EXPECT_EQ(read_file(m_path), CONTENTS);
    EXPECT_EQ(read_file(m_path, 7), "two");
    EXPECT_EQ(read_file(m_path, 0, 3), "one");
    EXPECT_EQ(read_file(m_path, 7, 2), "tw");
}

TEST_F(ReadFileTest, EmptyFileIsNotAnError)
{
    write("");
    EXPECT_EQ(read_file(m_path), "");
}

TEST_F(ReadFileTest, ReadsBigFiles)
{
    std::string contents(1000003, '\0');
    for (std::size_t i{}; i < contents.size(); ++i)
    {
        contents[i] = (char)(i % 251);
    }

    write(contents);
    EXPECT_TRUE(read_file(m_path) == contents);
    EXPECT_TRUE(read_file(m_path, 1000, 500000) == contents.substr(1000, 500000));
}

TEST_F(ReadFileTest, NothingIsLeftPastTheEnd)
{
    write("12345");
    EXPECT_EQ(read_file(m_path, 6), "");
    EXPECT_EQ(read_file(m_path, 6, 0), "");
}

TEST_F(ReadFileTest, NeverReturnsLessThanWasAskedFor)
{
    write("12345");
    EXPECT_EQ(read_file(m_path, 5), "");
    EXPECT_EQ(read_file(m_path, 5, 0), "");
    for (auto &&part : {read_file(m_path, 0, 6), read_file(m_path, 3, 3), read_file(m_path, 6, 1), read_file(m_path, 1, (std::size_t)-1)})
    {
        ASSERT_FALSE(part);
        EXPECT_EQ(part.error(), "`file.bin` is cut short.");
    }
}

TEST_F(ReadFileTest, SaysWhyItFailed)
{
    auto missing = read_file(m_path);
    ASSERT_FALSE(missing);
    EXPECT_EQ(missing.error(), "Couldn't open `file.bin`: " + std::make_error_code(std::errc::no_such_file_or_directory).message() + ".");

    EXPECT_FALSE(read_file(m_directory));

#ifdef _WIN32
    write("locked");
    auto *file = CreateFile(m_path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(file, INVALID_HANDLE_VALUE);
    auto locked = read_file(m_path);
    CloseHandle(file);
    ASSERT_FALSE(locked);
    EXPECT_EQ(locked.error(), "Couldn't open `file.bin`: " + std::make_error_code(std::errc::permission_denied).message() + ".");

    // Steam can have its files open for writing.
    file = CreateFile(m_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(file, INVALID_HANDLE_VALUE);
    EXPECT_EQ(read_file(m_path), "locked");
    CloseHandle(file);
#endif
}

// Most Windows PCs can't fit all of these letters in their own code page.
TEST_F(ReadFileTest, NamesAnyFile)
{
    auto missing = read_file(m_directory / u8"\u65E5\u00E9\u0416\U0001F600.bin");
    ASSERT_FALSE(missing);
    EXPECT_TRUE(missing.error().starts_with("Couldn't open `\u65E5\u00E9\u0416\U0001F600.bin`: ")) << missing.error();
}

#ifdef __linux__
TEST_F(ReadFileTest, ReadsFilesWithoutASize)
{
    auto maps = read_file("/proc/self/maps");
    ASSERT_TRUE(maps) << maps.error();
    EXPECT_NE(maps->find("[stack]"), std::string::npos);

    // This one never ends.
    EXPECT_EQ(read_file("/dev/zero", 0, 100000), std::string(100000, '\0'));
}
#endif

} // namespace
