#include "utility.hpp"

#include <simdutf.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

using namespace std::string_view_literals;

namespace source_dsp
{

namespace
{

constexpr std::size_t CHUNK_BYTES = 64 * 1024;

// simdutf only replaces what isn't valid between UTF-8 and UTF-16, so this does it for UTF-32. `convert` stops at the first character that isn't
// valid, and `length` says how much it wrote before that.
template <class Input, class Output>
std::size_t convert_with_replacement(
    std::basic_string_view<Input> text, Output *output, std::basic_string_view<Output> replacement, auto convert, auto length
) noexcept
{
    auto *position = output;
    while (!text.empty())
    {
        auto result = convert(text.data(), text.size(), position);
        if (result.error == simdutf::SUCCESS)
        {
            return (std::size_t)(position - output) + result.count;
        }

        position += length(text.data(), result.count);
        position  = std::ranges::copy(replacement, position).out;
        text.remove_prefix(result.count + 1);
    }

    return (std::size_t)(position - output);
}

// Streams don't say why they fail, but the system leaves the reason in `errno`.
auto describe_failure(std::string_view action, std::string_view name) noexcept
{
    return std::format("Couldn't {} `{}`: {}.", action, name, std::generic_category().message(errno));
}

} // namespace

std::optional<double> parse_number(const std::string &text) noexcept
{
    char *end{};
    auto  number = std::strtod(text.c_str(), &end);
    if (end == text.c_str() || !std::isfinite(number))
    {
        return {};
    }

    return number;
}

std::size_t convert_characters(std::string_view text, char16_t *output) noexcept
{
    return simdutf::convert_utf8_to_utf16_with_replacement(text.data(), text.size(), output);
}

std::size_t convert_characters(std::u16string_view text, char *output) noexcept
{
    return simdutf::convert_utf16_to_utf8_with_replacement(text.data(), text.size(), output);
}

std::size_t convert_characters(std::u16string_view text, char32_t *output) noexcept
{
    return convert_with_replacement(
        text,
        output,
        U"\uFFFD"sv,
        [](auto &&...arguments) noexcept { return simdutf::convert_utf16_to_utf32_with_errors(arguments...); },
        [](auto &&...arguments) noexcept { return simdutf::utf32_length_from_utf16(arguments...); }
    );
}

std::size_t convert_characters(std::u32string_view text, char *output) noexcept
{
    return convert_with_replacement(
        text,
        output,
        "\uFFFD"sv,
        [](auto &&...arguments) noexcept { return simdutf::convert_utf32_to_utf8_with_errors(arguments...); },
        [](auto &&...arguments) noexcept { return simdutf::utf8_length_from_utf32(arguments...); }
    );
}

std::size_t convert_characters(std::u32string_view text, char16_t *output) noexcept
{
    return convert_with_replacement(
        text,
        output,
        u"\uFFFD"sv,
        [](auto &&...arguments) noexcept { return simdutf::convert_utf32_to_utf16_with_errors(arguments...); },
        [](auto &&...arguments) noexcept { return simdutf::utf16_length_from_utf32(arguments...); }
    );
}

std::string_view ByteReader::read_text()
{
    auto text = read_bytes(m_bytes.find('\0'));
    read_bytes(1);

    return text;
}

std::string_view ByteReader::read_bytes(std::size_t size)
{
    m_is_valid = m_is_valid && size <= m_bytes.size();
    if (!m_is_valid)
    {
        return {};
    }

    auto bytes = m_bytes.substr(0, size);
    m_bytes.remove_prefix(size);

    return bytes;
}

std::string file_name(const std::filesystem::path &path) noexcept
{
    return convert_text<std::string>(path.filename().native());
}

std::expected<std::string, std::string> read_file(const std::filesystem::path &path, std::uint64_t offset, std::optional<std::size_t> size)
{
    auto name = file_name(path);
    auto fail = [&](std::string_view action) noexcept { return std::unexpected{describe_failure(action, name)}; };

    errno = 0;
    std::ifstream stream{path, std::ios::binary};
    if (!stream)
    {
        return fail("open");
    }

    if (offset > 0 && !stream.seekg((std::streamoff)offset))
    {
        return fail("read");
    }

    std::string contents{};
    auto        wanted = size.value_or(contents.max_size());
    while (contents.size() < wanted)
    {
        auto previous = contents.size();
        auto count    = std::min(wanted - previous, CHUNK_BYTES);
        contents.resize(previous + count);

        errno = 0;
        stream.read(contents.data() + previous, (std::streamsize)count);
        contents.resize(previous + (std::size_t)stream.gcount());
        if (!stream)
        {
            // The end of the file looks the same as an error, except for the reason.
            if (stream.bad() || errno != 0)
            {
                return fail("read");
            }

            break;
        }
    }

    if (size && contents.size() < size.value())
    {
        return std::unexpected{std::format("`{}` is cut short.", name)};
    }

    return contents;
}

std::expected<void, std::string> write_file(const std::filesystem::path &path, std::string_view contents)
{
    errno = 0;
    std::ofstream stream{path, std::ios::binary};
    stream.write(contents.data(), (std::streamsize)contents.size());
    stream.close();
    if (!stream)
    {
        return std::unexpected{describe_failure("write", file_name(path))};
    }

    return {};
}

} // namespace source_dsp
