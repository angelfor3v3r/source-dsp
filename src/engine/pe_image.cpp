#include "pe_image.hpp"

#include "decoder.hpp"
#include "utility.hpp"

#include <Zydis/Zydis.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <emmintrin.h>
#include <format>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <typeinfo>
#include <vector>
#include <Windows.h>

// This header needs a type that only Microsoft's own compiler has built in.
#define _ThrowInfo ThrowInfo
#include <rttidata.h>
#undef _ThrowInfo

using namespace std::string_view_literals;

namespace source_dsp
{

namespace
{

// The fixed part of the x64 unwind data, which `Windows.h` doesn't declare.
struct UnwindInfo
{
    std::uint8_t version : 3;
    std::uint8_t flags   : 5;
    std::uint8_t prolog_size;
    std::uint8_t code_count;
    std::uint8_t frame_register;
};

struct FoundString
{
    std::byte  *address{};
    std::size_t text_index{};
};

// A piece of a function, up to `end`. `start` is where the whole function starts, or null outside of functions.
struct FunctionPart
{
    std::byte *image{};
    std::byte *start{};
    std::byte *end{};
};

// Turns a decorated name into the C++ one, such as `class Queue<int>`.
auto undecorate(std::string_view decorated) noexcept
{
    // Only `std::type_info::name` can do this, so this makes a `std::type_info` of its own. In memory, that's a `TypeDescriptor`: two pointers, which
    // can be null here, and then the characters of the decorated name. Those are in the struct itself, so its size depends on the name.
    //
    // `name` saves its text in `spare`. The game's own `std::type_info` would still have that after the plugin unloads, so this leaves it alone.
    std::vector<char> descriptor(offsetof(TypeDescriptor, name));
    descriptor.append_range(decorated);
    descriptor.push_back('\0');

    auto *name = ((std::type_info *)descriptor.data())->name();

    return std::string{name == nullptr ? "" : name};
}

// Leaves out what can be written in different ways, so `Queue<struct Sound * __ptr64>` and `Queue<Sound *>` are the same.
auto simplify_name(std::string_view name)
{
    constexpr std::array KEYWORDS{"class "sv, "struct "sv, "union "sv, "enum "sv, "__ptr64"sv, " __ptr64"sv};
    auto                 is_word = [](std::uint8_t character) noexcept { return std::isalnum(character) != 0 || character == '_'; };
    std::string          simple{};
    while (!name.empty())
    {
        bool is_after_word = !simple.empty() && is_word(simple.back());
        bool is_in_word    = is_after_word && is_word(name[0]);
        auto keyword       = std::ranges::find_if(KEYWORDS, [&](auto &&text) { return name.starts_with(text); });
        if (!is_in_word && keyword != KEYWORDS.end())
        {
            name.remove_prefix(keyword->size());

            continue;
        }

        // The space in `unsigned int` matters.
        if (name[0] != ' ' || (is_after_word && name.size() > 1 && is_word(name[1])))
        {
            simple += name[0];
        }

        name.remove_prefix(1);
    }

    return simple;
}

// Returns how the decorated name of a class starts, after the part that says if it's a class or a struct. Its own name comes first, without the
// namespaces and template arguments.
auto find_decorated_start(std::string_view name)
{
    // This starts at the end, because a class in a function has that in front of its name, and `operator>>` would look like the end of arguments.
    std::int32_t depth{};
    auto         start = name.size();
    for (; start > 0; --start)
    {
        if (name[start - 1] == '>')
        {
            ++depth;
        }
        else if (name[start - 1] == '<')
        {
            --depth;
        }
        else if (depth == 0 && name.substr(0, start).ends_with("::"))
        {
            break;
        }
    }

    // Classes without a name are called something like `<unnamed-type-value>`, so a `<` right at the start has nothing to do with arguments.
    auto own_name  = name.substr(start);
    auto arguments = own_name.find('<', 1);

    return arguments == std::string_view::npos ? std::format("{}@", own_name) : std::format("?${}@", own_name.substr(0, arguments));
}

// The most bytes that an instruction can have after a distance, like the 0 in `cmp byte ptr [text], 0`.
constexpr std::ptrdiff_t MAX_IMMEDIATE_SIZE = 4;

// How many positions `find_distances` checks, and how many bytes it reads to do that.
constexpr std::size_t CHECKED_POSITIONS = 16;
constexpr std::size_t CHECKED_BYTES     = 19;

// Checks many positions at once for a distance that lands in a range, and returns a bit for each one that's worth a closer look. `offset` is where a
// distance of 0 at the first position would land in the range. Every x64 CPU has SSE2.
auto find_distances(const std::byte *code, std::uint32_t offset, std::uint32_t range_size)
{
    // SSE2 can only compare signed numbers. Flipping the top bit of both sides gives the same result for unsigned ones.
    constexpr std::uint32_t SIGN_BIT = 0x80000000;

    auto limit   = _mm_set1_epi32((std::int32_t)(range_size ^ SIGN_BIT));
    auto matches = _mm_setzero_si128();
    for (std::uint32_t i{}; i < 4; ++i)
    {
        auto offsets = _mm_add_epi32(_mm_set1_epi32((std::int32_t)((offset + i) ^ SIGN_BIT)), _mm_setr_epi32(0, 4, 8, 12));
        auto landing = _mm_add_epi32(_mm_loadu_si128((const __m128i *)(code + i)), offsets);
        matches      = _mm_or_si128(matches, _mm_cmplt_epi32(landing, limit));
    }

    if (_mm_movemask_epi8(matches) == 0)
    {
        return 0u;
    }

    // The byte before a distance is always a ModRM byte with this mode.
    auto modes = _mm_and_si128(_mm_loadu_si128((const __m128i *)(code - 1)), _mm_set1_epi8((char)0xC7));

    return (std::uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(modes, _mm_set1_epi8(0x05)));
}

bool is_code(const IMAGE_SECTION_HEADER &section) noexcept
{
    return (section.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
}

// Some PE files have sections that nothing can read, so reading them would crash.
bool is_readable(const IMAGE_SECTION_HEADER &section) noexcept
{
    return (section.Characteristics & IMAGE_SCN_MEM_READ) != 0;
}

bool is_data(const IMAGE_SECTION_HEADER &section) noexcept
{
    return is_readable(section) && !is_code(section);
}

FunctionPart find_function_part(std::byte *code) noexcept
{
    DWORD64 base{};
    auto   *function = RtlLookupFunctionEntry((DWORD64)code, &base, nullptr);
    if (function == nullptr)
    {
        return {};
    }

    // The compiler splits functions into parts. Each later part links back to the one before it.
    auto *end = (std::byte *)(base + function->EndAddress);
    for (;;)
    {
        auto *unwind_info = (UnwindInfo *)(base + function->UnwindData);
        if ((unwind_info->flags & UNW_FLAG_CHAININFO) == 0)
        {
            return {.image = (std::byte *)base, .start = (std::byte *)(base + function->BeginAddress), .end = end};
        }

        // The link follows the unwind codes, which are padded to an even count.
        auto *codes = (std::uint16_t *)(unwind_info + 1);
        function    = (RUNTIME_FUNCTION *)(codes + (unwind_info->code_count + 1) / 2 * 2);
    }
}

// Whether the instruction that has its distance at `position` ends at `end`. The bytes of two other instructions can look like one, such as the `add
// byte ptr [text], bh` in between a `je` and a `cmp eax, 5`.
bool is_instruction_end(const Decoder &decoder, std::span<std::byte> code, std::size_t position, const std::byte *end) noexcept
{
    auto *distance = &code[position];
    auto  is_match = [&](auto &&instruction, const std::byte *start) noexcept
    {
        auto &info = instruction.info;

        return (info.attributes & ZYDIS_ATTRIB_IS_RELATIVE) != 0
            && info.raw.disp.size == 32
            && start + info.raw.disp.offset == distance
            && start + info.length == end;
    };
    DWORD64 base{};
    auto   *function = RtlLookupFunctionEntry((DWORD64)distance, &base, nullptr);
    if (function != nullptr)
    {
        auto *start = (std::byte *)(base + function->BeginAddress);
        bool  is_real{};
        auto  result = decoder.for_each(
            {start, (std::byte *)(base + function->EndAddress)},
            [&](auto &&instruction) noexcept
            {
                auto *address = start + instruction.offset;
                if (address + instruction.info.length <= distance)
                {
                    return true;
                }

                is_real = is_match(instruction, address);

                return false;
            }
        );

        // Jump tables aren't instructions, so this might not get to `distance`.
        if (result)
        {
            return is_real;
        }
    }

    // Small functions aren't in the image's list, so this doesn't know where they start and tries every place that the instruction could start at.
    constexpr std::size_t MAX_BYTES_BEFORE = ZYDIS_MAX_INSTRUCTION_LENGTH - sizeof(std::int32_t);

    for (std::size_t i = 1; i <= std::min(position, MAX_BYTES_BEFORE); ++i)
    {
        auto bytes       = code.subspan(position - i);
        auto instruction = decoder.decode(bytes);
        if (instruction && is_match(*instruction, bytes.data()))
        {
            return true;
        }
    }

    return false;
}

// x64 code refers to strings by their distance from the next instruction, usually with a `lea`. `copies` has to be sorted by address.
void find_uses_by_distance(std::span<std::byte> code, std::span<FoundString> copies, std::span<std::vector<std::byte *>> uses)
{
    Decoder decoder{Architecture::X64};
    auto    check = [&](std::size_t position) noexcept
    {
        std::int32_t distance{};
        std::memcpy(&distance, &code[position], sizeof(distance));

        auto *target = &code[position] + sizeof(distance) + distance;
        auto  copy   = std::ranges::lower_bound(copies, target, {}, &FoundString::address);
        for (; copy != copies.end() && copy->address <= target + MAX_IMMEDIATE_SIZE; ++copy)
        {
            auto *next_instruction = copy->address - distance;
            if (is_instruction_end(decoder, code, position, next_instruction))
            {
                uses[copy->text_index].emplace_back(next_instruction);
            }
        }
    };

    // `find_distances` also reads the byte before each position.
    auto       *lowest     = copies.front().address;
    auto        range_size = (std::uint32_t)(copies.back().address - lowest + MAX_IMMEDIATE_SIZE) + 1;
    std::size_t i          = 1;
    for (; i + CHECKED_BYTES <= code.size(); i += CHECKED_POSITIONS)
    {
        auto offset = (std::uint32_t)(&code[i] + sizeof(std::int32_t) + MAX_IMMEDIATE_SIZE - lowest);
        for (auto positions = find_distances(&code[i], offset, range_size); positions != 0; positions &= positions - 1)
        {
            check(i + (std::size_t)std::countr_zero(positions));
        }
    }

    for (; i + sizeof(std::int32_t) <= code.size(); ++i)
    {
        check(i);
    }
}

// Returns the end of the instruction that has a pointer at `position`, or null.
std::byte *find_instruction_end(const Decoder &decoder, std::span<std::byte> code, std::size_t position) noexcept
{
    // Several instructions could have the pointer there, such as `cmp byte ptr [text], 0` and the `cmp eax, text` inside of it. Decoding from the
    // wrong place gets back in step after a few instructions, so most of the places up to this far ahead find the real one.
    constexpr std::size_t BYTES_BEFORE = 64;

    // How many of those places say that the instruction ends this many bytes after `position`.
    std::array<std::size_t, ZYDIS_MAX_INSTRUCTION_LENGTH> votes{};
    for (auto start = position - std::min(position, BYTES_BEFORE); start < position; ++start)
    {
        // Most of these start in the middle of an instruction, so errors are normal here.
        (void)decoder.for_each(
            code.subspan(start),
            [&](auto &&instruction) noexcept
            {
                auto &info  = instruction.info;
                auto  begin = start + instruction.offset;
                auto  end   = begin + info.length;

                // Calls and jumps have a distance there. It can look like a pointer, but it never is one.
                bool is_relative = (info.attributes & ZYDIS_ATTRIB_IS_RELATIVE) != 0;
                auto is_pointer  = [&](auto &&part) noexcept { return !is_relative && part.size == 32 && begin + part.offset == position; };
                if (is_pointer(info.raw.disp) || std::ranges::any_of(info.raw.imm, is_pointer))
                {
                    ++votes[end - position];
                }

                return end < position;
            }
        );
    }

    auto most = std::ranges::max_element(votes);

    return *most == 0 ? nullptr : &code[position] + std::distance(votes.begin(), most);
}

std::optional<ReferenceKind> classify(const ZydisDecodedInstruction &instruction, const Operands &operands, std::size_t operand_index) noexcept
{
    auto &operand = operands[operand_index];
    if (instruction.mnemonic == ZYDIS_MNEMONIC_CALL && operand.type == ZYDIS_OPERAND_TYPE_IMMEDIATE)
    {
        return ReferenceKind::Call;
    }

    if (operand.type != ZYDIS_OPERAND_TYPE_MEMORY || operand.mem.base != ZYDIS_REGISTER_RIP)
    {
        return {};
    }

    if (instruction.mnemonic == ZYDIS_MNEMONIC_CMP)
    {
        return ReferenceKind::Compare;
    }

    if (instruction.mnemonic == ZYDIS_MNEMONIC_LEA)
    {
        return ReferenceKind::Address;
    }

    if (instruction.mnemonic == ZYDIS_MNEMONIC_MOVSS && operand_index == 1)
    {
        return ReferenceKind::LoadFloat;
    }

    if (instruction.mnemonic != ZYDIS_MNEMONIC_MOV)
    {
        return {};
    }

    if (operand_index == 1)
    {
        return ReferenceKind::Load;
    }

    auto &source = operands[1];
    if (source.type == ZYDIS_OPERAND_TYPE_IMMEDIATE && operand.size == 32 && (std::int32_t)source.imm.value.s == -1)
    {
        return ReferenceKind::StoreMinusOne;
    }

    return {};
}

} // namespace

template <class Headers>
std::vector<std::byte *> PeImage<Headers>::find_bytes(std::string_view bytes) const
{
    std::vector<std::byte *> found{};
    for (auto &&section : sections())
    {
        if (!is_data(section))
        {
            continue;
        }

        std::string_view data{from_rva<char>(section.VirtualAddress), section.Misc.VirtualSize};
        for (auto offset = data.find(bytes); offset != std::string_view::npos; offset = data.find(bytes, offset + 1))
        {
            found.emplace_back(from_rva<std::byte>(section.VirtualAddress + offset));
        }
    }

    return found;
}

template <class Headers>
template <class T>
std::vector<std::byte *> PeImage<Headers>::find_values(T value) const
{
    std::vector<std::byte *> found{};
    for (auto &&section : sections())
    {
        if (!is_data(section))
        {
            continue;
        }

        std::span values{from_rva<T>(section.VirtualAddress), section.Misc.VirtualSize / sizeof(T)};
        for (auto &&candidate : values)
        {
            if (candidate == value)
            {
                found.emplace_back((std::byte *)&candidate);
            }
        }
    }

    return found;
}

template <class Headers>
void PeImage<Headers>::find_uses(std::span<const std::vector<std::byte *>> strings, std::span<std::vector<std::byte *>> uses) const
{
    std::vector<FoundString> copies{};
    for (std::size_t i{}; i < strings.size(); ++i)
    {
        for (auto &&address : strings[i])
        {
            copies.emplace_back(address, i);
        }
    }

    if (copies.empty())
    {
        return;
    }

    // Short texts can have hundreds of thousands of copies, so this makes them quick to look up.
    std::ranges::sort(copies, {}, &FoundString::address);

    if constexpr (IS_64_BIT)
    {
        for (auto &&section : sections())
        {
            if (is_code(section))
            {
                find_uses_by_distance({from_rva<std::byte>(section.VirtualAddress), section.Misc.VirtualSize}, copies, uses);
            }
        }
    }
    else
    {
        Decoder decoder{Architecture::X86};
        auto    relocations = find_relocations();
        for (auto &&section : sections())
        {
            if (!is_code(section))
            {
                continue;
            }

            std::span code{from_rva<std::byte>(section.VirtualAddress), section.Misc.VirtualSize};
            auto      check = [&](std::size_t position) noexcept
            {
                auto pointer = read_value<std::uint32_t>({(char *)code.data(), code.size()}, position);
                if (!pointer)
                {
                    return;
                }

                auto *target = m_base + (pointer.value() - image_base());
                auto  found  = std::ranges::equal_range(copies, target, {}, &FoundString::address);
                auto *end    = found.empty() ? nullptr : find_instruction_end(decoder, code, position);
                if (end == nullptr)
                {
                    return;
                }

                for (auto &&copy : found)
                {
                    uses[copy.text_index].emplace_back(end);
                }
            };

            for (auto &&rva : relocations)
            {
                if (rva >= section.VirtualAddress)
                {
                    check(rva - section.VirtualAddress);
                }
            }

            // Some programs don't have that list, so this tries every position. Once in a while, that also finds something that only looks like a
            // use.
            for (std::size_t i{}; relocations.empty() && i < code.size(); ++i)
            {
                check(i);
            }
        }
    }
}

template <class Headers>
std::vector<std::uint32_t> PeImage<Headers>::find_relocations() const
{
    auto                      &directory = headers()->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
    auto                       bytes     = bytes_at(directory.VirtualAddress);
    ByteReader                 reader{bytes.substr(0, directory.Size)};
    std::vector<std::uint32_t> relocations{};
    for (;;)
    {
        auto block = reader.read<IMAGE_BASE_RELOCATION>();
        if (block.SizeOfBlock < sizeof(block))
        {
            return relocations;
        }

        // This is empty if the block is damaged and doesn't fit.
        auto       entry_bytes = reader.read_bytes(block.SizeOfBlock - sizeof(block));
        ByteReader entries{entry_bytes};
        for (std::size_t i{}; i < entry_bytes.size() / sizeof(std::uint16_t); ++i)
        {
            // This is a list of blocks, and each has 16-bit entries with a type and the rest of the address.
            constexpr std::size_t OFFSET_BITS = 12;

            auto entry = entries.read<std::uint16_t>();
            if (entry >> OFFSET_BITS == IMAGE_REL_BASED_HIGHLOW)
            {
                relocations.emplace_back(block.VirtualAddress + (entry & ((1u << OFFSET_BITS) - 1)));
            }
        }
    }
}

std::vector<std::byte *> Image64::find_pointers(const void *address) const
{
    return find_values(address);
}

template <class Headers>
auto PeImage<Headers>::find_all_vtables() -> std::span<Vtable>
{
    if (m_vtables)
    {
        return *m_vtables;
    }

    using Locator   = _s_RTTICompleteObjectLocator;
    using Hierarchy = _s_RTTIClassHierarchyDescriptor;

    // The addresses in those are pointers in 32-bit images, and count from the image's start in 64-bit ones.
    auto to_rva = [&](std::uint32_t value) noexcept { return IS_64_BIT ? value : value - (std::uint32_t)image_base(); };

    // Only 64-bit locators end with their own address. For 32-bit ones, the first base class always has to be the class itself. Copy protection can
    // scramble the base classes, so this doesn't look at them if it doesn't have to.
    auto is_real = [&](std::size_t rva, const Locator &locator) noexcept
    {
        if constexpr (IS_64_BIT)
        {
            return (std::uint32_t)locator.pSelf == rva;
        }
        else
        {
            auto hierarchy  = read_at<Hierarchy>(to_rva((std::uint32_t)locator.pClassDescriptor)).value_or(Hierarchy{});
            auto base_class = read_at<std::uint32_t>(to_rva((std::uint32_t)hierarchy.pBaseClassArray)).value_or(0);

            return read_at<std::uint32_t>(to_rva(base_class)) == (std::uint32_t)locator.pTypeDescriptor;
        }
    };

    auto is_code_at = [&](std::size_t rva) noexcept
    {
        return std::ranges::any_of(
            sections(),
            [&](auto &&section)
            { return is_code(section) && rva >= section.VirtualAddress && rva - section.VirtualAddress < section.Misc.VirtualSize; }
        );
    };

    m_vtables.emplace();
    for (auto &&section : sections())
    {
        // Some PE files keep their constants next to the code, so this looks there too.
        if (!is_readable(section))
        {
            continue;
        }

        std::span pointers{from_rva<Pointer>(section.VirtualAddress), section.Misc.VirtualSize / sizeof(Pointer)};
        for (auto &&pointer : pointers)
        {
            auto locator_rva = pointer - image_base();
            if (locator_rva >= headers()->OptionalHeader.SizeOfImage)
            {
                continue;
            }

            // Every vtable has a pointer to a locator in front of it. 32-bit ones don't have `pSelf`, which is the last member.
            constexpr auto LOCATOR_SIZE = IS_64_BIT ? sizeof(Locator) : offsetof(Locator, pSelf);

            auto bytes = bytes_at(locator_rva);
            if (bytes.size() < LOCATOR_SIZE)
            {
                continue;
            }

            Locator locator{};
            std::memcpy(&locator, bytes.data(), LOCATOR_SIZE);

            constexpr std::uint32_t SIGNATURE = IS_64_BIT ? COL_SIG_REV1 : COL_SIG_REV0;
            if (locator.signature != SIGNATURE || !is_real(locator_rva, locator))
            {
                continue;
            }

            // The name comes after two pointers.
            auto name = text_at(to_rva((std::uint32_t)locator.pTypeDescriptor) + 2 * sizeof(Pointer));
            if (!name.starts_with(".?AV") && !name.starts_with(".?AU"))
            {
                continue;
            }

            // Other bytes can look like a pointer to a locator, but what comes after them isn't a vtable. For 64-bit pointers outside of the code,
            // that's so unlikely that this doesn't check them. Checking them would also leave out vtables that someone hooked.
            auto vtable_rva = (std::size_t)((std::byte *)(&pointer + 1) - m_base);
            auto function   = read_at<Pointer>(vtable_rva).value_or(0) - image_base();
            if ((!IS_64_BIT || is_code(section)) && !is_code_at(function))
            {
                continue;
            }

            m_vtables->emplace_back(Vtable{.name = name, .offset = (std::uint32_t)locator.offset, .address = to_slot(vtable_rva)});
        }
    }

    return *m_vtables;
}

template <class Headers>
auto PeImage<Headers>::find_vtables(std::string_view name) -> std::vector<Vtable>
{
    // Every decorated name starts with `.?AV` for a class or `.?AU` for a struct.
    constexpr std::size_t KIND_SIZE = 4;

    bool is_decorated = name.starts_with('.');
    auto simple       = simplify_name(name);
    auto start        = find_decorated_start(simple);
    auto is_match     = [&](auto &&vtable)
    {
        if (is_decorated)
        {
            return vtable.name == name;
        }

        // Big games have thousands of classes, so this only undecorates the ones that start right.
        if (!vtable.name.substr(KIND_SIZE).starts_with(start))
        {
            return false;
        }

        auto [known, is_new] = m_names.try_emplace(vtable.name);
        if (is_new)
        {
            known->second = simplify_name(undecorate(vtable.name));
        }

        return known->second == simple;
    };

    std::vector<Vtable> found{};
    std::ranges::copy_if(find_all_vtables(), std::back_inserter(found), is_match);
    std::ranges::stable_sort(found, {}, &Vtable::offset);

    return found;
}

template <class Headers>
auto PeImage<Headers>::find_vtable(std::string_view name) -> Slot
{
    auto vtables = find_vtables(name);

    return vtables.empty() || vtables.front().offset != 0 ? Slot{} : vtables.front().address;
}

template <class Headers>
auto PeImage<Headers>::find_import(std::string_view module_name, std::string_view function_name) const noexcept -> Slot
{
    // This bit means that the function only has a number.
    constexpr auto IS_ORDINAL = IS_64_BIT ? (Pointer)IMAGE_ORDINAL_FLAG64 : (Pointer)IMAGE_ORDINAL_FLAG32;

    std::size_t rva = headers()->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    for (;; rva += sizeof(IMAGE_IMPORT_DESCRIPTOR))
    {
        auto import = read_at<IMAGE_IMPORT_DESCRIPTOR>(rva).value_or(IMAGE_IMPORT_DESCRIPTOR{});
        if (import.Name == 0)
        {
            return {};
        }

        if (text_at(import.Name) != module_name)
        {
            continue;
        }

        for (std::size_t offset{};; offset += sizeof(Pointer))
        {
            auto name = read_at<Pointer>(import.OriginalFirstThunk + offset).value_or(0);
            if (name == 0)
            {
                break;
            }

            if ((name & IS_ORDINAL) == 0 && text_at((std::size_t)name + offsetof(IMAGE_IMPORT_BY_NAME, Name)) == function_name)
            {
                return to_slot(import.FirstThunk + offset);
            }
        }
    }
}

template <class Headers>
std::string_view PeImage<Headers>::bytes_at(std::size_t rva) const noexcept
{
    for (auto &&section : sections())
    {
        auto offset = rva - section.VirtualAddress;
        if (is_readable(section) && rva >= section.VirtualAddress && offset < section.Misc.VirtualSize)
        {
            return {from_rva<char>(rva), section.Misc.VirtualSize - offset};
        }
    }

    return {};
}

template <class Headers>
std::string_view PeImage<Headers>::text_at(std::size_t rva) const noexcept
{
    auto bytes = bytes_at(rva);

    return {bytes.data(), std::min(bytes.size(), bytes.find('\0'))};
}

std::optional<Image32> Image32::load(std::string_view file)
{
    auto dos_header = read_value<IMAGE_DOS_HEADER>(file, 0).value_or(IMAGE_DOS_HEADER{});
    if (dos_header.e_magic != IMAGE_DOS_SIGNATURE || dos_header.e_lfanew < 0)
    {
        return {};
    }

    // A damaged file could ask for up to 4 GB. Half-Life's engine needs far less than this.
    constexpr std::size_t MAX_SIZE = 256 * 1024 * 1024;

    auto headers = read_value<IMAGE_NT_HEADERS32>(file, (std::size_t)dos_header.e_lfanew).value_or(IMAGE_NT_HEADERS32{});
    if (headers.Signature != IMAGE_NT_SIGNATURE
        || headers.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC
        || headers.OptionalHeader.SizeOfImage > MAX_SIZE)
    {
        return {};
    }

    // The section headers come last, so everything before their end has to be there.
    auto sections_position =
        (std::size_t)dos_header.e_lfanew + offsetof(IMAGE_NT_HEADERS32, OptionalHeader) + headers.FileHeader.SizeOfOptionalHeader;
    auto headers_size = std::max(
        sections_position + headers.FileHeader.NumberOfSections * sizeof(IMAGE_SECTION_HEADER), (std::size_t)dos_header.e_lfanew + sizeof(headers)
    );
    if (headers_size > file.size() || headers_size > headers.OptionalHeader.SizeOfImage)
    {
        return {};
    }

    Image32 image{headers.OptionalHeader.SizeOfImage};
    std::memcpy(image.m_data.data(), file.data(), headers_size);
    for (auto &&section : image.sections())
    {
        // The headers stay in use, so no section may replace them.
        auto size = std::min(section.SizeOfRawData, section.Misc.VirtualSize);
        if ((std::size_t)section.PointerToRawData + size > file.size()
            || section.VirtualAddress < headers_size
            || (std::size_t)section.VirtualAddress + section.Misc.VirtualSize > image.m_data.size())
        {
            return {};
        }

        std::memcpy(image.m_data.data() + section.VirtualAddress, file.data() + section.PointerToRawData, size);
        if (is_code(section) && image.m_code_end == 0)
        {
            image.m_code_begin = section.VirtualAddress;
            image.m_code_end   = section.VirtualAddress + size;
        }
    }

    return image;
}

std::optional<std::uint32_t> Image32::to_address(std::uint32_t pointer) const noexcept
{
    auto base = headers()->OptionalHeader.ImageBase;

    return pointer >= base && pointer - base < m_data.size() ? std::optional{pointer - base} : std::nullopt;
}

std::vector<std::uint32_t> Image32::find_pointers(std::uint32_t address) const
{
    return to_addresses(find_values(to_pointer(address)));
}

std::vector<Instruction32> Image32::find_function(std::uint32_t address, std::uint32_t &start) const
{
    constexpr std::byte PUSH{0x68};
    for (auto use = m_code_begin; use + sizeof(address) < m_code_end; ++use)
    {
        if (m_data[use] != PUSH || at<std::uint32_t>(use + 1) != to_pointer(address))
        {
            continue;
        }

        start = find_function_start(use);
        if (start != 0)
        {
            return decode(start);
        }
    }

    return {};
}

std::vector<std::uint32_t> Image32::to_addresses(const std::vector<std::byte *> &places) const noexcept
{
    std::vector<std::uint32_t> addresses{};
    for (auto &&place : places)
    {
        addresses.emplace_back((std::uint32_t)(place - m_base));
    }

    return addresses;
}

std::uint32_t Image32::find_function_start(std::uint32_t code) const noexcept
{
    constexpr std::byte     CALL{0xE8};
    constexpr std::uint32_t CALL_SIZE = 5;
    constexpr std::uint32_t ALIGNMENT = 16;

    // Compilers put functions at multiples of 16 bytes, and other code calls them. Both together don't happen in the middle of one.
    std::uint32_t start{};
    for (auto address = m_code_begin; address + CALL_SIZE <= m_code_end; ++address)
    {
        if (m_data[address] != CALL)
        {
            continue;
        }

        auto target = address + CALL_SIZE + at<std::uint32_t>(address + 1);
        if (target % ALIGNMENT == 0 && target > m_code_begin && target <= code)
        {
            start = std::max(start, target);
        }
    }

    return start;
}

std::vector<Instruction32> Image32::decode(std::uint32_t address) const noexcept
{
    std::vector<Instruction32> instructions{};
    Decoder                    decoder{Architecture::X86};

    // 32-bit functions don't say where they end, so this goes on until an `int3` or something that isn't an instruction.
    (void)decoder.for_each(
        std::span{m_data}.subspan(address, m_code_end - address),
        [&](auto &&decoded) noexcept
        {
            constexpr std::size_t MAX_INSTRUCTIONS = 2000;
            auto                 &info             = decoded.info;
            if (instructions.size() == MAX_INSTRUCTIONS || info.mnemonic == ZYDIS_MNEMONIC_INT3)
            {
                return false;
            }

            auto &instruction = instructions.emplace_back(Instruction32{.mnemonic = info.mnemonic});
            auto  operands    = decoder.decode_operands(decoded);
            for (std::size_t i{}; i < info.operand_count_visible; ++i)
            {
                auto &operand = operands[i];
                if (operand.type == ZYDIS_OPERAND_TYPE_IMMEDIATE)
                {
                    auto next          = address + (std::uint32_t)decoded.offset + info.length;
                    instruction.number = (std::uint32_t)operand.imm.value.u + (operand.imm.is_relative ? next : 0);
                }
                else if (operand.type == ZYDIS_OPERAND_TYPE_MEMORY)
                {
                    instruction.memory     = (std::uint32_t)operand.mem.disp.value;
                    instruction.base       = operand.mem.base;
                    instruction.is_indexed = operand.mem.index != ZYDIS_REGISTER_NONE && operand.mem.scale == sizeof(float);
                }
                else if (operand.type == ZYDIS_OPERAND_TYPE_REGISTER && i == 0)
                {
                    instruction.target = operand.reg.value;
                }
            }

            return true;
        }
    );

    return instructions;
}

// `find_strings` is in the header, so other files need these.
template class PeImage<IMAGE_NT_HEADERS64>;
template class PeImage<IMAGE_NT_HEADERS32>;

std::byte *find_function_start(std::byte *code) noexcept
{
    return find_function_part(code).start;
}

std::vector<Reference> decode_references(std::byte *code)
{
    std::vector<Reference>   references{};
    std::vector<std::byte *> jump_tables{};
    Decoder                  decoder{Architecture::X64};

    auto [image, start, end] = find_function_part(code);
    if (start == nullptr)
    {
        return references;
    }

    // Remembers the jump table that an instruction reads. Returns false if the instruction is in one itself.
    auto check_jump_tables = [&](auto &&instruction, std::byte *address) noexcept
    {
        // The compiler puts jump tables after the instructions of a part, so there's only data from here on.
        if (std::ranges::contains(jump_tables, address))
        {
            return false;
        }

        // `switch` reads its jump table with something like `mov ecx, [image + rax * 4 + table]`. The table can be in a later part of the function.
        auto &info = instruction.info;
        if (info.mnemonic == ZYDIS_MNEMONIC_MOV && info.raw.sib.scale == 2 && info.raw.disp.size == 32)
        {
            auto *table = image + info.raw.disp.value;
            if (find_function_part(table).start == start)
            {
                jump_tables.emplace_back(table);
            }
        }

        return true;
    };

    auto add_references = [&](auto &&instruction, std::byte *address) noexcept
    {
        if (!check_jump_tables(instruction, address))
        {
            return false;
        }

        // Most instructions don't refer to anything, so skip their operands.
        auto &info = instruction.info;
        if ((info.attributes & ZYDIS_ATTRIB_IS_RELATIVE) == 0)
        {
            return true;
        }

        auto operands = decoder.decode_operands(instruction);
        for (std::size_t i{}; i < info.operand_count_visible; ++i)
        {
            auto    kind = classify(info, operands, i);
            ZyanU64 target{};
            if (kind && ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&info, &operands[i], (ZyanU64)address, &target)))
            {
                references.emplace_back(kind.value(), (std::byte *)target);
            }
        }

        return true;
    };

    auto decode_parts = [&](std::byte *position, auto &&visit) noexcept
    {
        for (auto part = find_function_part(position); part.start == start; part = find_function_part(position))
        {
            // The first bytes of a jump table might not be an instruction at all. The next part is still fine, so errors don't matter here.
            (void)decoder.for_each(
                {position, part.end}, [&](auto &&instruction) noexcept { return visit(instruction, position + instruction.offset); }
            );

            position = part.end;
        }
    };

    // The table might be read before `code`, so go through that first.
    decode_parts(start, [&](auto &&instruction, std::byte *address) noexcept { return address < code && check_jump_tables(instruction, address); });
    decode_parts(code, add_references);

    return references;
}

} // namespace source_dsp
