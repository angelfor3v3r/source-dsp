#include "pe_image.hpp"

#include "utility.hpp"

#include <Zydis/Zydis.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <emmintrin.h>
#include <map>
#include <optional>
#include <span>
#include <string_view>
#include <vector>
#include <Windows.h>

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
    std::byte *start{};
    std::byte *end{};
};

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

// Some DLLs have sections that nothing can read, so reading them would crash.
bool is_data(const IMAGE_SECTION_HEADER &section) noexcept
{
    return (section.Characteristics & IMAGE_SCN_MEM_READ) != 0 && !is_code(section);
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
            return {.start = (std::byte *)(base + function->BeginAddress), .end = end};
        }

        // The link follows the unwind codes, which are padded to an even count.
        auto *codes = (std::uint16_t *)(unwind_info + 1);
        function    = (RUNTIME_FUNCTION *)(codes + (unwind_info->code_count + 1) / 2 * 2);
    }
}

// Returns `expected` if an instruction with its distance at `position` really ends there, or null. Where it starts isn't known, so this tries every
// place.
std::byte *find_next_instruction(const ZydisDecoder &decoder, std::span<std::byte> code, std::size_t position, std::byte *expected) noexcept
{
    constexpr std::size_t MAX_BYTES_BEFORE = ZYDIS_MAX_INSTRUCTION_LENGTH - sizeof(std::int32_t);

    for (std::size_t i = 1; i <= std::min(position, MAX_BYTES_BEFORE); ++i)
    {
        auto                    bytes = code.subspan(position - i);
        ZydisDecodedInstruction instruction{};
        if (ZYAN_SUCCESS(ZydisDecoderDecodeInstruction(&decoder, nullptr, bytes.data(), bytes.size(), &instruction))
            && (instruction.attributes & ZYDIS_ATTRIB_IS_RELATIVE) != 0
            && instruction.raw.disp.offset == i
            && bytes.data() + instruction.length == expected)
        {
            return expected;
        }
    }

    return nullptr;
}

std::optional<ReferenceKind> classify(
    const ZydisDecodedInstruction &instruction, const std::array<ZydisDecodedOperand, ZYDIS_MAX_OPERAND_COUNT> &operands, std::size_t operand_index
) noexcept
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

void Image64::find_uses(std::span<const std::vector<std::byte *>> strings, std::span<std::vector<std::byte *>> uses) const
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

    auto [lowest, highest] = std::ranges::minmax(copies, {}, &FoundString::address);
    auto range_size        = (std::uint32_t)(highest.address - lowest.address + MAX_IMMEDIATE_SIZE) + 1;

    ZydisDecoder decoder{};
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);

    for (auto &&section : sections())
    {
        if (!is_code(section))
        {
            continue;
        }

        // x64 code refers to strings by their distance from the next instruction, usually with a `lea`.
        std::span code{from_rva<std::byte>(section.VirtualAddress), section.Misc.VirtualSize};
        auto      check = [&](std::size_t position) noexcept
        {
            std::int32_t distance{};
            std::memcpy(&distance, &code[position], sizeof(distance));

            auto *target = &code[position] + sizeof(distance) + distance;
            for (auto &&[address, text_index] : copies)
            {
                if (address < target || address > target + MAX_IMMEDIATE_SIZE)
                {
                    continue;
                }

                auto *next_instruction = find_next_instruction(decoder, code, position, address - distance);
                if (next_instruction != nullptr)
                {
                    uses[text_index].emplace_back(next_instruction);
                }
            }
        };

        // `find_distances` also reads the byte before each position.
        std::size_t i = 1;
        for (; i + CHECKED_BYTES <= code.size(); i += CHECKED_POSITIONS)
        {
            auto offset = (std::uint32_t)(&code[i] + sizeof(std::int32_t) + MAX_IMMEDIATE_SIZE - lowest.address);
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
}

std::vector<std::byte *> Image64::find_pointers(const void *address) const
{
    return find_values(address);
}

std::map<std::uint32_t, void **> Image64::find_vtables(std::string_view name) const
{
    // The name is inside of the class's type descriptor. The object locator in front of its vtable has the descriptor's distance from the DLL's base.
    constexpr std::size_t DESCRIPTOR_NAME = 16;

    // The names are from Microsoft's compiler.
    struct RTTICompleteObjectLocator
    {
        std::uint32_t signature{};
        std::uint32_t offset{};
        std::uint32_t cdOffset{};
        std::uint32_t pTypeDescriptor{};
        std::uint32_t pClassDescriptor{};
        std::uint32_t pSelf{};
    };

    std::map<std::uint32_t, void **> vtables{};
    for (auto &&text : find_strings(name))
    {
        for (auto &&reference : find_values((std::uint32_t)(text - DESCRIPTOR_NAME - m_base)))
        {
            auto *locator = (RTTICompleteObjectLocator *)(reference - offsetof(RTTICompleteObjectLocator, pTypeDescriptor));
            if (!contains(locator) || locator->pSelf != (std::uint32_t)((std::byte *)locator - m_base))
            {
                continue;
            }

            auto pointers = find_pointers(locator);
            if (!pointers.empty())
            {
                vtables.emplace(locator->offset, (void **)pointers.front() + 1);
            }
        }
    }

    return vtables;
}

void **Image64::find_vtable(std::string_view name) const
{
    auto vtables = find_vtables(name);
    auto first   = vtables.find(0);

    return first == vtables.end() ? nullptr : first->second;
}

void **Image64::find_import(std::string_view module_name, std::string_view function_name) const noexcept
{
    auto &directory = headers()->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    for (auto *import = from_rva<IMAGE_IMPORT_DESCRIPTOR>(directory.VirtualAddress); import->Name != 0; ++import)
    {
        if (from_rva<char>(import->Name) != module_name)
        {
            continue;
        }

        auto *name = from_rva<IMAGE_THUNK_DATA64>(import->OriginalFirstThunk);
        auto *slot = from_rva<void *>(import->FirstThunk);
        for (; name->u1.AddressOfData != 0; ++name, ++slot)
        {
            if (!IMAGE_SNAP_BY_ORDINAL64(name->u1.Ordinal) && from_rva<IMAGE_IMPORT_BY_NAME>(name->u1.AddressOfData)->Name == function_name)
            {
                return slot;
            }
        }
    }

    return nullptr;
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
    ZydisDecoder decoder{};
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LEGACY_32, ZYDIS_STACK_WIDTH_32);

    constexpr std::size_t MAX_INSTRUCTIONS = 2000;

    std::vector<Instruction32>                               instructions{};
    ZydisDecodedInstruction                                  decoded{};
    std::array<ZydisDecodedOperand, ZYDIS_MAX_OPERAND_COUNT> operands{};
    while (instructions.size() < MAX_INSTRUCTIONS
           && ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, m_data.data() + address, m_code_end - address, &decoded, operands.data()))
           && decoded.mnemonic != ZYDIS_MNEMONIC_INT3)
    {
        auto &instruction = instructions.emplace_back(Instruction32{.mnemonic = decoded.mnemonic});
        for (std::size_t i{}; i < decoded.operand_count_visible; ++i)
        {
            auto &operand = operands[i];
            if (operand.type == ZYDIS_OPERAND_TYPE_IMMEDIATE)
            {
                instruction.number = (std::uint32_t)operand.imm.value.u + (operand.imm.is_relative ? address + decoded.length : 0);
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

        address += decoded.length;
    }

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
    ZydisDecoder decoder{};
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);

    std::vector<Reference> references{};
    auto                   part  = find_function_part(code);
    auto                  *start = part.start;
    while (start != nullptr && part.start == start)
    {
        while (code < part.end)
        {
            ZydisDecoderContext     context{};
            ZydisDecodedInstruction instruction{};
            if (!ZYAN_SUCCESS(ZydisDecoderDecodeInstruction(&decoder, &context, code, ZYDIS_MAX_INSTRUCTION_LENGTH, &instruction)))
            {
                return references;
            }

            // Most instructions don't refer to anything, so skip their operands.
            if ((instruction.attributes & ZYDIS_ATTRIB_IS_RELATIVE) != 0)
            {
                std::array<ZydisDecodedOperand, ZYDIS_MAX_OPERAND_COUNT> operands{};
                if (ZYAN_SUCCESS(ZydisDecoderDecodeOperands(&decoder, &context, &instruction, operands.data(), instruction.operand_count_visible)))
                {
                    for (std::size_t i{}; i < instruction.operand_count_visible; ++i)
                    {
                        auto    kind = classify(instruction, operands, i);
                        ZyanU64 target{};
                        if (kind && ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&instruction, &operands[i], (ZyanU64)code, &target)))
                        {
                            references.emplace_back(kind.value(), (std::byte *)target);
                        }
                    }
                }
            }

            code += instruction.length;
        }

        part = find_function_part(code);
    }

    return references;
}

} // namespace source_dsp
