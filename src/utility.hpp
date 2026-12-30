#pragma once

#include <algorithm>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <optional>
#include <random>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>

namespace source_dsp
{

template <class T>
concept Number = std::integral<T> || std::floating_point<T>;

constexpr std::uint32_t DEFAULT_SEED = 1;

// Gives the same numbers for the same seed, so exports match and a failing test keeps failing.
class Random
{
public:
    explicit Random(std::uint32_t seed = DEFAULT_SEED) : m_generator{seed} {}

    // The minimum can't be larger than the maximum.
    template <Number T>
    T next(T minimum, T maximum)
    {
        if constexpr (sizeof(T) == 1)
        {
            // `std::uniform_int_distribution` doesn't support 8-bit types.
            return (T)next<std::int16_t>(minimum, maximum);
        }
        else if constexpr (std::integral<T>)
        {
            return std::uniform_int_distribution{minimum, maximum}(m_generator);
        }
        else
        {
            return std::uniform_real_distribution{minimum, maximum}(m_generator);
        }
    }

    void restart(std::uint32_t seed) { m_generator.seed(seed); }

private:
    std::mt19937 m_generator;
};

// Turns decibels into what to multiply samples by.
template <std::floating_point T>
T to_linear(T decibels) noexcept
{
    return std::pow((T)10, decibels / (T)20);
}

// The opposite of `to_linear`.
template <std::floating_point T>
T to_decibels(T linear) noexcept
{
    return (T)20 * std::log10(linear);
}

// Any kind of text, such as a literal, a `std::string` or a `std::wstring_view`.
template <class T>
concept Text = requires(const T &text) { std::basic_string_view{text}; };

// The size of a character says whether the text is UTF-8, UTF-16 or UTF-32. A `wchar_t` is UTF-16 on Windows and UTF-32 on Linux.
template <class T>
using Encoding = std::conditional_t<sizeof(T) == sizeof(char), char, std::conditional_t<sizeof(T) == sizeof(char16_t), char16_t, char32_t>>;

// Returns the number that a text starts with, or nothing if it doesn't start with one.
std::optional<double> parse_number(const std::string &text) noexcept;

// `convert_text` uses these, so call that instead. They return how many characters they wrote.
std::size_t convert_characters(std::string_view text, char16_t *output) noexcept;
std::size_t convert_characters(std::u16string_view text, char *output) noexcept;
std::size_t convert_characters(std::u16string_view text, char32_t *output) noexcept;
std::size_t convert_characters(std::u32string_view text, char *output) noexcept;
std::size_t convert_characters(std::u32string_view text, char16_t *output) noexcept;

// Converts any text to another kind of string, like `convert_text<std::wstring>("text")`. It never fails, since anything that isn't valid turns into
// U+FFFD. Text that has the right encoding already is only copied.
template <class String, Text T>
auto convert_text(const T &text) noexcept
{
    std::basic_string_view view{text};

    using Input  = Encoding<typename decltype(view)::value_type>;
    using Output = Encoding<typename String::value_type>;

    if constexpr (std::same_as<Input, Output>)
    {
        return String{view.begin(), view.end()};
    }
    else if constexpr (std::same_as<Input, char> && std::same_as<Output, char32_t>)
    {
        return convert_text<String>(convert_text<std::u16string>(view));
    }
    else
    {
        // Smaller characters can take up to four for each one. Bigger ones never take more than there were.
        constexpr std::size_t MAX_GROWTH = sizeof(Input) > sizeof(Output) ? 4 : 1;

        String result{};
        result.resize_and_overwrite(
            view.size() * MAX_GROWTH,
            [&](auto *output, std::size_t) noexcept
            { return convert_characters(std::basic_string_view{(const Input *)view.data(), view.size()}, (Output *)output); }
        );

        return result;
    }
}

// Whether a character only continues the one before it.
template <class T>
bool is_continuation(T character) noexcept
{
    if constexpr (sizeof(T) == sizeof(char))
    {
        return (character & 0xC0) == 0x80;
    }
    else if constexpr (sizeof(T) == sizeof(char16_t))
    {
        return (character & 0xFC00) == 0xDC00;
    }
    else
    {
        return false;
    }
}

// For the arrays with a fixed size that plugin formats use. Converts any text to what `output` holds and ends it with a null terminator. If it
// doesn't fit, it ends after the last whole character that does.
template <Text T, std::ranges::contiguous_range Output>
void copy_text(const T &text, Output &&output) noexcept
{
    std::span characters{output};
    if (characters.empty())
    {
        return;
    }

    auto converted = convert_text<std::basic_string<std::ranges::range_value_t<Output>>>(text);
    auto size      = std::min(converted.size(), characters.size() - 1);
    while (size > 0 && size < converted.size() && is_continuation(converted[size]))
    {
        --size;
    }

    std::ranges::copy_n(converted.begin(), (std::ptrdiff_t)size, characters.begin());
    characters[size] = {};
}

// The last part of a path, for messages. `path::string` uses the PC's own code page on Windows, and throws if a letter isn't in it.
std::string file_name(const std::filesystem::path &path) noexcept;

// Returns a function from an object's virtual table as a `T`, for classes from a game that we don't have the real type of.
template <class T>
auto get_virtual(void *object, std::uint16_t index) noexcept
{
    return (T)(*(void ***)object)[index];
}

// Copies a value out of a file's bytes, or returns nothing if they end before it.
template <class T>
std::optional<T> read_value(std::string_view bytes, std::size_t offset) noexcept
{
    if (offset > bytes.size() || bytes.size() - offset < sizeof(T))
    {
        return {};
    }

    T value{};
    std::memcpy(&value, bytes.data() + offset, sizeof(T));

    return value;
}

// Reads values out of some bytes, from start to end. Once one doesn't fit in what's left, everything after that is empty too.
class ByteReader
{
public:
    explicit ByteReader(std::string_view bytes) noexcept : m_bytes{bytes} {}

    bool is_valid() const noexcept { return m_is_valid; }

    template <class T>
    T read()
    {
        return read_value<T>(read_bytes(sizeof(T)), 0).value_or(T{});
    }

    // Reads up to the next null terminator, which isn't part of the text.
    std::string_view read_text();

    std::string_view read_bytes(std::size_t size);

private:
    std::string_view m_bytes{};
    bool             m_is_valid = true;
};

// Reads `size` bytes from `offset`, or everything after it. You get the exact bytes, so this works for both text and binary files, and for files that
// don't know their size, like the ones in `/proc`. The error says which file it was and why. Having less than `size` bytes is an error too. Without a
// `size`, starting past the end returns an empty string.
std::expected<std::string, std::string> read_file(const std::filesystem::path &path, std::uint64_t offset = 0, std::optional<std::size_t> size = {});

// Writes exactly these bytes, and replaces the file if there already is one. The error says which file it was and why.
std::expected<void, std::string> write_file(const std::filesystem::path &path, std::string_view contents);

} // namespace source_dsp
