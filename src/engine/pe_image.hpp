#pragma once

#include "utility.hpp"

#include <Zydis/Zydis.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <vector>
#include <Windows.h>

namespace source_dsp
{

enum class ReferenceKind : std::uint8_t
{
    Call = 0,
    Load,
    LoadFloat,
    Address,
    Compare,
    StoreMinusOne,
};

// A direct call, or an access to a global variable or its address.
struct Reference
{
    bool operator== (const Reference &) const = default;

    ReferenceKind kind{};
    std::byte    *target{};
};

// What 32-bit and 64-bit PE files (DLLs and EXEs) have in common once they're laid out like Windows loads them.
template <class Headers>
class PeImage
{
public:
    static constexpr bool IS_64_BIT = std::is_same_v<Headers, IMAGE_NT_HEADERS64>;

    // Says where something in the image is. `Image64` is loaded, so it uses a pointer. `Image32` isn't, so it counts from the image's start.
    using Slot = std::conditional_t<IS_64_BIT, void **, std::uint32_t>;

    struct Vtable
    {
        // The decorated name of its class, inside of the image.
        std::string_view name{};

        // Where an object keeps the pointer to it. This is 0, unless it's for another base class of a class with several.
        std::uint32_t offset{};

        Slot address{};
    };

    bool contains(const void *address) const noexcept { return address >= m_base && address < m_base + headers()->OptionalHeader.SizeOfImage; }

    // Returns the vtable of every class and struct that was built with RTTI. This only goes over the image the first time, so use the same one for
    // more lookups.
    std::span<Vtable> find_all_vtables();

    // Returns the vtables of a class or struct, sorted by their offset. There's more than one if several base classes have virtual functions, or if
    // several classes have this name, which can happen in unnamed namespaces.
    //
    // `name` is the C++ name, such as `source_dsp::Engine` or `Queue<int>`, or a decorated one, such as `.?AVEngine@source_dsp@@`. A template needs
    // all of its arguments, including the default ones, and they're spelled like `typeid(T).name()` does it, such as `__int64` instead of `long long`
    // and `Sound const *` instead of `const Sound *`.
    std::vector<Vtable> find_vtables(std::string_view name);

    // Returns the vtable at the start of a class's objects, or null.
    Slot find_vtable(std::string_view name);

    // Returns the import table slot of a function, or null.
    Slot find_import(std::string_view module_name, std::string_view function_name) const noexcept;

protected:
    using Pointer = std::conditional_t<IS_64_BIT, std::uint64_t, std::uint32_t>;

    explicit PeImage(std::byte *base) noexcept : m_base{base} {}

    // Returns every copy of some bytes outside of the code.
    std::vector<std::byte *> find_bytes(std::string_view bytes) const;

    // Returns every copy of a string outside of the code. With the null terminator, a string has to end where `text` does, but it can start earlier.
    // Without it, `text` can be anywhere in a string.
    template <Text T>
    auto find_strings(const T &text, bool include_null_terminator = true) const
    {
        // This needs `()`, because `{}` would make a list that has the text as its only item.
        std::basic_string characters(std::basic_string_view{text});
        if (include_null_terminator)
        {
            characters.push_back({});
        }

        return find_bytes({(char *)characters.data(), characters.size() * sizeof(characters[0])});
    }

    // Returns the code after every use of each string that `find_strings` finds. Code points to the start of a string, so each text has to be the
    // start of one, even without the null terminator. Pass them all in one call, since that only goes over the code once.
    template <Text T, std::size_t COUNT>
    auto find_string_uses(const T (&texts)[COUNT], bool include_null_terminator = true) const
    {
        std::array<std::vector<std::byte *>, COUNT> strings{};
        std::ranges::transform(texts, strings.begin(), [&](auto &&text) { return find_strings(text, include_null_terminator); });

        std::array<std::vector<std::byte *>, COUNT> uses{};
        find_uses(strings, uses);

        return uses;
    }

    // Returns every place outside of the code that has this value, which is aligned to its size.
    template <class T>
    std::vector<std::byte *> find_values(T value) const;

    std::span<IMAGE_SECTION_HEADER> sections() const noexcept { return {IMAGE_FIRST_SECTION(headers()), headers()->FileHeader.NumberOfSections}; }

    template <class T>
    T *from_rva(std::size_t rva) const noexcept
    {
        return (T *)(m_base + rva);
    }

    auto *headers() const noexcept { return from_rva<Headers>((std::size_t)from_rva<IMAGE_DOS_HEADER>(0)->e_lfanew); }

    std::byte *m_base{};

private:
    // Adds the code after every use of the copies of each string to the same place in `uses`.
    void find_uses(std::span<const std::vector<std::byte *>> strings, std::span<std::vector<std::byte *>> uses) const;

    // Returns where each 32-bit pointer in the image is. Windows uses this list to load the image at another address.
    std::vector<std::uint32_t> find_relocations() const;

    // What the image's own pointers count from.
    Pointer image_base() const noexcept
    {
        if constexpr (IS_64_BIT)
        {
            return (Pointer)m_base;
        }
        else
        {
            return headers()->OptionalHeader.ImageBase;
        }
    }

    // Returns everything from `rva` to the end of its section, or nothing if it can't be read.
    std::string_view bytes_at(std::size_t rva) const noexcept;

    std::string_view text_at(std::size_t rva) const noexcept;

    template <class T>
    auto read_at(std::size_t rva) const noexcept
    {
        return read_value<T>(bytes_at(rva), 0);
    }

    Slot to_slot(std::size_t rva) const noexcept
    {
        if constexpr (IS_64_BIT)
        {
            return from_rva<void *>(rva);
        }
        else
        {
            return (Slot)rva;
        }
    }

    std::optional<std::vector<Vtable>> m_vtables{};

    // The C++ names that lookups needed so far, by the decorated name. Undecorating them again for each lookup would be slow.
    std::unordered_map<std::string_view, std::string> m_names{};
};

// Finds things in a loaded 64-bit PE file without fixed addresses or byte patterns.
class Image64 final : public PeImage<IMAGE_NT_HEADERS64>
{
public:
    explicit Image64(HMODULE module) noexcept : PeImage{(std::byte *)module} {}

    using PeImage::find_string_uses;
    using PeImage::find_strings;

    // Returns every place outside of the code that has this address.
    std::vector<std::byte *> find_pointers(const void *address) const;
};

// An instruction in a 32-bit PE file, with the parts that help to find things.
struct Instruction32
{
    ZydisMnemonic mnemonic{};

    // An immediate value, or where a call goes.
    std::optional<std::uint32_t> number{};

    // The fixed part of an address.
    std::optional<std::uint32_t> memory{};

    // What's added to it.
    ZydisRegister base{};

    // The register it writes to.
    ZydisRegister target{};

    // Whether it goes over an array of 4-byte values.
    bool is_indexed{};
};

// Finds things in a 32-bit PE file, which this process can't load. All addresses here count from the image's start.
class Image32 final : public PeImage<IMAGE_NT_HEADERS32>
{
public:
    // `file` is the whole PE file. Returns nothing if it's damaged.
    static std::optional<Image32> load(std::string_view file);

    Image32(Image32 &&) noexcept             = default;
    Image32 &operator= (Image32 &&) noexcept = default;

    // Returns 0 for anything outside of the image.
    template <class T>
    T at(std::uint32_t address) const noexcept
    {
        return read_value<T>({(const char *)m_data.data(), m_data.size()}, address).value_or(T{});
    }

    // Turns a pointer from the image into an address, if it points into the image.
    std::optional<std::uint32_t> to_address(std::uint32_t pointer) const noexcept;

    std::uint32_t to_pointer(std::uint32_t address) const noexcept { return headers()->OptionalHeader.ImageBase + address; }

    // The same as in `PeImage`, but with addresses.
    template <Text T>
    auto find_strings(const T &text, bool include_null_terminator = true) const
    {
        return to_addresses(PeImage::find_strings(text, include_null_terminator));
    }

    template <Text T, std::size_t COUNT>
    auto find_string_uses(const T (&texts)[COUNT], bool include_null_terminator = true) const
    {
        std::array<std::vector<std::uint32_t>, COUNT> uses{};
        std::ranges::transform(
            PeImage::find_string_uses(texts, include_null_terminator), uses.begin(), [&](auto &&places) { return to_addresses(places); }
        );

        return uses;
    }

    // Returns every place outside of the code that has a pointer to this address.
    std::vector<std::uint32_t> find_pointers(std::uint32_t address) const;

    // Returns the function that pushes a pointer to `address` as an argument, and sets `start` to where it starts.
    std::vector<Instruction32> find_function(std::uint32_t address, std::uint32_t &start) const;

private:
    explicit Image32(std::size_t size) noexcept : PeImage{nullptr}, m_data(size) { m_base = m_data.data(); }

    std::vector<std::uint32_t> to_addresses(const std::vector<std::byte *> &places) const noexcept;

    // Returns the start of the last function that starts before `code`, or 0.
    std::uint32_t find_function_start(std::uint32_t code) const noexcept;

    // Decodes until the padding after the function.
    std::vector<Instruction32> decode(std::uint32_t address) const noexcept;

    std::uint32_t          m_code_begin{};
    std::uint32_t          m_code_end{};
    std::vector<std::byte> m_data{};
};

// Returns the entry point of the function in a loaded PE file that contains `code`, or null.
std::byte *find_function_start(std::byte *code) noexcept;

// Decodes from `code` to the end of its function and returns the references in order.
std::vector<Reference> decode_references(std::byte *code);

} // namespace source_dsp
