// These search the test program itself, so they don't need any games.

#include "engine/pe_image.hpp"
#include "utility.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <typeinfo>
#include <Windows.h>

using namespace source_dsp;

namespace
{

constexpr char    WHOLE_TEXT[]    = "a text to look for";
constexpr char    LONGER_TEXT[]   = "before a text to look for";
constexpr char    COMPARED_TEXT[] = "a text to compare";
constexpr char    UNUSED_TEXT[]   = "a text without any uses";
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

// The last byte of the `je` and the `cmp eax` after it look like `add byte ptr [UNUSED_TEXT], bh`. Using `rbx` puts this in the list of functions.
[[gnu::noinline]] void look_like_a_use() noexcept
{
    asm("je 1f\n"
        "1:\n"
        ".byte 0x3D\n"
        ".long %c0 - . - 4"
        :
        : "i"(UNUSED_TEXT)
        : "cc", "rbx");
}

// This has its jump table in a second part, like the compiler sometimes does. The table's bytes look like a `lea`. Clang can't split functions in
// `asm`, so this writes both parts into the program's list of functions.
asm(".text\n"
    ".globl jump_by_table\n"
    "jump_by_table:\n"
    "leaq __ImageBase(%rip), %rdx\n"
    "movl jump_table@IMGREL(%rdx,%rax,4), %ecx\n"
    "addq %rdx, %rcx\n"
    "jmpq *%rcx\n"
    ".globl second_part\n"
    "second_part:\n"
    "retq\n"
    "jump_table:\n"
    "leaq jump_by_table(%rip), %rax\n"
    "nop\n"
    "second_part_end:\n"

    ".section .xdata,\"dr\"\n"
    ".p2align 2\n"
    "first_info:\n"
    ".byte 0x01, 0, 0, 0\n"
    "second_info:\n"
    ".byte 0x21, 0, 0, 0\n"
    ".long jump_by_table@IMGREL, second_part@IMGREL, first_info@IMGREL\n"

    ".section .pdata,\"dr\"\n"
    ".p2align 2\n"
    ".long jump_by_table@IMGREL, second_part@IMGREL, first_info@IMGREL\n"
    ".long second_part@IMGREL, second_part_end@IMGREL, second_info@IMGREL\n"
    ".text\n");
extern "C" void jump_by_table();
extern "C" void second_part();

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

// The compiler makes up a new name for unnamed namespaces every time, so these need a real one.
namespace scanned
{

class InNamespace final : public First
{};

struct Outer final : First
{
    struct Inner final : First
    {};
};

template <class T, class Other = unsigned int>
struct Template final : First
{
    struct Inner final : First
    {};

    T     value{};
    Other other_value{};
};

namespace nested::scanned
{

class Repeated final : public First
{};

} // namespace nested::scanned

struct : First
{
} unnamed{};

std::unique_ptr<First> operator>> (const Outer &, const InNamespace &) noexcept
{
    class Local final : public First
    {};

    return std::make_unique<Local>();
}

} // namespace scanned

TEST(PeImageTest, StopsAtJumpTables)
{
    auto references = decode_references((std::byte *)&jump_by_table);
    ASSERT_EQ(references.size(), 1);
    EXPECT_EQ(references[0].target, (std::byte *)GetModuleHandle(nullptr));

    // The first part reads the table, and this starts after it.
    EXPECT_TRUE(decode_references((std::byte *)&second_part).empty());
}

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
        auto [uses]                       = image.find_string_uses({text}, include_null_terminator);
        auto *start                       = (std::byte *)function;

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

TEST(PeImageTest, IgnoresBytesThatOnlyLookLikeAUse)
{
    constexpr std::ptrdiff_t MAX_SIZE = 64;
    look_like_a_use();

    Image64 image{GetModuleHandle(nullptr)};
    auto [uses] = image.find_string_uses({UNUSED_TEXT});
    auto *start = (std::byte *)look_like_a_use;
    EXPECT_TRUE(std::ranges::none_of(uses, [&](auto &&use) { return use > start && use - start < MAX_SIZE; }));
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
    EXPECT_EQ(vtables[0].offset, 0);
    EXPECT_EQ(vtables[0].address, *(void ***)&both);
    EXPECT_EQ(vtables[1].offset, second_offset);
    EXPECT_EQ(vtables[1].address, *(void ***)second);

    EXPECT_EQ(image.find_vtable(name), *(void ***)&both);
    EXPECT_EQ(image.find_vtable("Missing"), nullptr);
}

TEST(PeImageTest, FindsAllVtables)
{
    Both                   both{};
    scanned::Template<int> of_template{};

    Image64 image{GetModuleHandle(nullptr)};
    auto    vtables = image.find_all_vtables();
    auto    count   = [&](void **address, std::string_view name)
    { return std::ranges::count_if(vtables, [&](auto &&vtable) { return vtable.address == address && vtable.name == name; }); };
    EXPECT_EQ(count(*(void ***)&both, typeid(both).raw_name()), 1);
    EXPECT_EQ(count(*(void ***)(Second *)&both, typeid(both).raw_name()), 1);
    EXPECT_EQ(count(*(void ***)&of_template, typeid(of_template).raw_name()), 1);

    // The second time uses what it remembered.
    EXPECT_EQ(image.find_all_vtables().data(), vtables.data());
}

TEST(PeImageTest, FindsVtablesByTheirCppName)
{
    scanned::InNamespace               in_namespace{};
    scanned::Outer                     outer{};
    scanned::Outer::Inner              inner{};
    scanned::nested::scanned::Repeated repeated{};

    Image64 image{GetModuleHandle(nullptr)};
    EXPECT_EQ(image.find_vtable("scanned::InNamespace"), *(void ***)&in_namespace);
    EXPECT_EQ(image.find_vtable("scanned::Outer"), *(void ***)&outer);
    EXPECT_EQ(image.find_vtable("scanned::Outer::Inner"), *(void ***)&inner);
    EXPECT_EQ(image.find_vtable("scanned::nested::scanned::Repeated"), *(void ***)&repeated);

    EXPECT_EQ(image.find_vtable("scanned::<unnamed-type-unnamed>"), *(void ***)&scanned::unnamed);

    auto  local       = outer >> in_namespace;
    auto &local_class = *local;
    EXPECT_EQ(image.find_vtable(typeid(local_class).name()), *(void ***)local.get());

    // Decorated names work too.
    EXPECT_EQ(image.find_vtable(".?AVInNamespace@scanned@@"), *(void ***)&in_namespace);
    EXPECT_EQ(image.find_vtable(typeid(repeated).raw_name()), *(void ***)&repeated);

    // The name has to match as a whole.
    EXPECT_EQ(image.find_vtable("InNamespace"), nullptr);
    EXPECT_EQ(image.find_vtable("Outer::Inner"), nullptr);
}

TEST(PeImageTest, FindsVtablesOfTemplates)
{
    scanned::Template<int>                                      of_int{};
    scanned::Template<int>::Inner                               inner{};
    scanned::Template<scanned::Outer, int>                      of_struct{};
    scanned::Template<scanned::Template<int>, scanned::Outer *> of_template{};
    scanned::Template<void (scanned::Outer::*)() const>         of_function{};

    Image64 image{GetModuleHandle(nullptr)};
    EXPECT_EQ(image.find_vtable("scanned::Template<int, unsigned int>"), *(void ***)&of_int);
    EXPECT_EQ(image.find_vtable("scanned::Template<int, unsigned int>::Inner"), *(void ***)&inner);
    EXPECT_EQ(image.find_vtable("scanned::Template<scanned::Template<int, unsigned int>, scanned::Outer *>"), *(void ***)&of_template);
    EXPECT_EQ(image.find_vtable("scanned::Template<void (__cdecl scanned::Outer::*)(void) const, unsigned int>"), *(void ***)&of_function);
    EXPECT_EQ(image.find_vtable(typeid(of_struct).raw_name()), *(void ***)&of_struct);

    // Spaces and words like `struct` don't matter.
    EXPECT_EQ(image.find_vtable("scanned::Template<scanned::Outer, int>"), *(void ***)&of_struct);
    EXPECT_EQ(image.find_vtable("struct scanned::Template<struct scanned::Outer,int>"), *(void ***)&of_struct);

    // The default argument is missing.
    EXPECT_EQ(image.find_vtable("scanned::Template<int>"), nullptr);
}

TEST(PeImageTest, FindsImports)
{
    Image64 image{GetModuleHandle(nullptr)};
    auto  **slot = image.find_import("KERNEL32.dll", "GetModuleHandleW");
    ASSERT_NE(slot, nullptr);
    EXPECT_EQ(*slot, (void *)GetProcAddress(GetModuleHandle(L"kernel32.dll"), "GetModuleHandleW"));

    EXPECT_EQ(image.find_import("KERNEL32.dll", "Missing"), nullptr);
    EXPECT_EQ(image.find_import("Missing.dll", "GetModuleHandleW"), nullptr);
}

TEST(PeImageTest, SearchesA32BitDll)
{
    auto file = read_file(SOURCE_DSP_SCANNED_DLL);
    ASSERT_TRUE(file.has_value());

    auto image = Image32::load(file.value());
    ASSERT_TRUE(image.has_value());

    // Each object starts with a pointer to its vtable, and then has a number.
    auto is_vtable_of = [&](std::uint32_t vtable, std::uint32_t number) noexcept
    { return std::ranges::any_of(image->find_pointers(vtable), [&](auto &&object) { return image->at<std::uint32_t>(object + 4) == number; }); };

    auto vtables = image->find_vtables("scanned::Both");
    ASSERT_EQ(vtables.size(), 2);
    EXPECT_EQ(vtables[0].offset, 0);
    EXPECT_TRUE(is_vtable_of(vtables[0].address, 0x1111));
    EXPECT_EQ(vtables[1].offset, 8);
    EXPECT_TRUE(is_vtable_of(vtables[1].address, 0x2222));

    auto of_template = image->find_vtable("scanned::Template<scanned::First *, unsigned int>");
    EXPECT_TRUE(is_vtable_of(of_template, 0x3333));
    EXPECT_EQ(image->find_vtable(".?AU?$Template@PAUFirst@scanned@@I@scanned@@"), of_template);
    EXPECT_EQ(image->find_vtable("scanned::Missing"), 0);

    // Before Windows loads a DLL, each slot leads to the function's name instead.
    auto slot = image->find_import("KERNEL32.dll", "GetTickCount");
    ASSERT_NE(slot, 0);
    EXPECT_TRUE(std::ranges::contains(image->find_strings("GetTickCount"), image->at<std::uint32_t>(slot) + offsetof(IMAGE_IMPORT_BY_NAME, Name)));
    EXPECT_EQ(image->find_import("KERNEL32.dll", "Missing"), 0);
}

TEST(PeImageTest, FindsWhereA32BitDllUsesText)
{
    constexpr auto TEXT = "a text to look for";
    auto           file = read_file(SOURCE_DSP_SCANNED_DLL);
    ASSERT_TRUE(file.has_value());

    auto original = Image32::load(file.value());
    ASSERT_TRUE(original.has_value());

    auto texts = original->find_strings(TEXT);
    ASSERT_EQ(texts.size(), 1);

    // Plant the text's address where it isn't used.
    constexpr std::uint32_t PLACEHOLDER = 0x51115111;

    auto             address = original->to_pointer(texts[0]);
    std::string_view placeholder{(const char *)&PLACEHOLDER, sizeof(PLACEHOLDER)};
    std::size_t      planted{};
    for (auto i = file->find(placeholder); i != std::string::npos; i = file->find(placeholder, i))
    {
        file->replace(i, sizeof(address), (char *)&address, sizeof(address));
        ++planted;
    }

    ASSERT_EQ(planted, 2);

    auto image = Image32::load(file.value());
    ASSERT_TRUE(image.has_value());

    // There's a numbered `nop` after each use, and the number comes after its first 3 bytes.
    auto [uses] = image->find_string_uses({TEXT});
    ASSERT_EQ(uses.size(), 6);
    for (std::size_t i{}; i < uses.size(); ++i)
    {
        EXPECT_EQ(image->at<std::uint32_t>(uses[i] + 3), 0x51110001 + i);
    }

    // Without its list of pointers, it still finds all of them.
    auto  header                                                           = (std::size_t)((IMAGE_DOS_HEADER *)file->data())->e_lfanew;
    auto *headers                                                          = (IMAGE_NT_HEADERS32 *)&file.value()[header];
    headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC] = {};

    auto stripped = Image32::load(file.value());
    ASSERT_TRUE(stripped.has_value());

    auto [stripped_uses] = stripped->find_string_uses({TEXT});
    EXPECT_TRUE(std::ranges::includes(stripped_uses, uses));
}
