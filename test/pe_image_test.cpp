// These search the test program itself, so they don't need any games.

#include "engine/pe_image.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <typeinfo>
#include <Windows.h>

using namespace source_dsp;

namespace
{

constexpr char    WHOLE_TEXT[]    = "a text to look for";
constexpr char    LONGER_TEXT[]   = "before a text to look for";
constexpr char    COMPARED_TEXT[] = "a text to compare";
constexpr wchar_t WIDE_TEXT[]     = L"a wide text to look for";

[[gnu::noinline]] auto *use_text() noexcept
{
    return WHOLE_TEXT;
}

[[gnu::noinline]] auto *use_wide_text() noexcept
{
    return WIDE_TEXT;
}

// Compares the first 1, 2 and 4 characters with a number, which comes after the distance to the text.
[[gnu::noinline]] bool compare_text() noexcept
{
    bool is_first_equal{};
    bool are_two_equal{};
    bool are_four_equal{};
    asm("cmpb $0x61, %1"
        : "=@cce"(is_first_equal)
        : "m"(COMPARED_TEXT));
    asm("cmpw $0x2061, %1"
        : "=@cce"(are_two_equal)
        : "m"(COMPARED_TEXT));
    asm("cmpl $0x65742061, %1"
        : "=@cce"(are_four_equal)
        : "m"(COMPARED_TEXT));

    return is_first_equal && are_two_equal && are_four_equal;
}

struct First
{
    virtual ~First() = default;

    std::int32_t value{};
};

struct Second
{
    virtual ~Second() = default;

    std::int32_t value{};
};

struct Both final : First,
                    Second
{};

} // namespace

TEST(PeImageTest, FindsEveryKindOfText)
{
    Image64 image{GetModuleHandle(nullptr)};
    auto    has = [](auto &&found, const void *text) { return std::ranges::contains(found, (std::byte *)text); };

    // The end of a longer string counts too, but other parts only do without the null terminator.
    auto whole = image.find_strings(WHOLE_TEXT);
    EXPECT_TRUE(has(whole, WHOLE_TEXT));
    EXPECT_TRUE(has(whole, LONGER_TEXT + 7));
    EXPECT_FALSE(has(image.find_strings(std::string_view{WHOLE_TEXT, 6}), WHOLE_TEXT));
    EXPECT_TRUE(has(image.find_strings(std::string_view{WHOLE_TEXT, 6}, false), WHOLE_TEXT));
    EXPECT_FALSE(has(image.find_strings(std::string_view{WHOLE_TEXT + 2, 4}), WHOLE_TEXT + 2));
    EXPECT_TRUE(has(image.find_strings(std::string_view{WHOLE_TEXT + 2, 4}, false), WHOLE_TEXT + 2));

    EXPECT_TRUE(has(image.find_strings(WIDE_TEXT), WIDE_TEXT));
    EXPECT_FALSE(has(image.find_strings("a wide text to look for"), WIDE_TEXT));
}

TEST(PeImageTest, FindsWhereTextIsUsed)
{
    ASSERT_STREQ(use_text(), WHOLE_TEXT);
    ASSERT_STREQ(use_wide_text(), WIDE_TEXT);

    Image64 image{GetModuleHandle(nullptr)};
    auto    is_used = [&](auto &&text, auto *function, bool include_null_terminator = true)
    {
        constexpr std::ptrdiff_t MAX_SIZE = 64;

        auto [uses] = image.find_string_uses({text}, include_null_terminator);
        auto *start = (std::byte *)function;

        return std::ranges::any_of(uses, [&](auto &&use) { return use > start && use - start < MAX_SIZE; });
    };

    EXPECT_TRUE(is_used(std::string_view{WHOLE_TEXT}, use_text));
    EXPECT_TRUE(is_used((const char *)WHOLE_TEXT, use_text));
    EXPECT_TRUE(is_used(std::wstring_view{WIDE_TEXT}, use_wide_text));
    EXPECT_FALSE(is_used(std::string_view{"a wide text to look for"}, use_wide_text));

    // Code only points to the start of a string.
    EXPECT_FALSE(is_used(std::string_view{WHOLE_TEXT, 6}, use_text));
    EXPECT_TRUE(is_used(std::string_view{WHOLE_TEXT, 6}, use_text, false));
    EXPECT_FALSE(is_used(std::string_view{WHOLE_TEXT + 2, 4}, use_text, false));
    EXPECT_TRUE(is_used(std::wstring_view{WIDE_TEXT, 6}, use_wide_text, false));

    // Each text gets its own uses.
    auto [longer, whole] = image.find_string_uses({LONGER_TEXT, WHOLE_TEXT});
    EXPECT_FALSE(whole.empty());
    EXPECT_NE(longer, whole);
    EXPECT_EQ(whole, image.find_string_uses({WHOLE_TEXT})[0]);
}

// The distance to a text isn't always the last part of an instruction.
TEST(PeImageTest, FindsUsesWithBytesAfterTheDistance)
{
    constexpr std::ptrdiff_t MAX_SIZE = 64;

    ASSERT_TRUE(compare_text());

    Image64 image{GetModuleHandle(nullptr)};
    auto [uses]  = image.find_string_uses({COMPARED_TEXT});
    auto *start  = (std::byte *)compare_text;
    auto  is_own = [&](auto &&use) noexcept { return use > start && use - start < MAX_SIZE; };
    EXPECT_EQ(std::ranges::count_if(uses, is_own), 3);
}

TEST(PeImageTest, FindsTheVtableOfEachBase)
{
    Both    both{};
    Image64 image{GetModuleHandle(nullptr)};
    auto   *name          = typeid(Both).raw_name();
    auto   *second        = (Second *)&both;
    auto    second_offset = (std::uint32_t)((std::byte *)second - (std::byte *)&both);

    auto vtables = image.find_vtables(name);
    ASSERT_EQ(vtables.size(), 2);
    EXPECT_EQ(vtables[0], *(void ***)&both);
    EXPECT_EQ(vtables[second_offset], *(void ***)second);

    EXPECT_EQ(image.find_vtable(name), *(void ***)&both);
    EXPECT_EQ(image.find_vtable(".?AVMissing@@"), nullptr);
}
