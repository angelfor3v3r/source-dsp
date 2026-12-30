#include "preset_file.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

using namespace std::string_view_literals;

namespace source_dsp
{

namespace
{

// Returns nothing unless the whole word is a number.
std::optional<float> read_number(std::string_view word) noexcept
{
    float number{};
    auto  result = std::from_chars(word.data(), word.data() + word.size(), number);
    if (result.ec != std::errc{} || result.ptr != word.data() + word.size())
    {
        return {};
    }

    return number;
}

} // namespace

std::optional<std::vector<FilePreset>> parse_presets(std::string_view source)
{
    constexpr std::string_view SPACES   = " \t\r\n";
    constexpr std::string_view BRACKETS = "{}()";
    constexpr std::string_view WORD_END = " \t\r\n{}()\"";
    std::vector<FilePreset>    presets{};
    std::int32_t               depth{};
    bool                       needs_number{};
    for (std::size_t i{}; i < source.size();)
    {
        auto rest = source.substr(i);
        if (SPACES.contains(rest.front()))
        {
            ++i;

            continue;
        }

        if (rest.starts_with("//"))
        {
            i = std::min(source.find('\n', i), source.size());

            continue;
        }

        // The engine would read a name as the first setting.
        if (rest.front() == '"')
        {
            auto end = std::min(source.find('"', i + 1), source.size());
            if (depth > 0)
            {
                presets.back().name = source.substr(i + 1, end - i - 1);
                needs_number        = false;
            }

            i = end + 1;

            continue;
        }

        auto word  = rest.substr(0, BRACKETS.contains(rest.front()) ? 1 : rest.find_first_of(WORD_END));
        word       = word.substr(0, word.find("//"));
        i         += word.size();
        if (word == "{")
        {
            ++depth;
            if (depth == 1)
            {
                presets.emplace_back();
                needs_number = true;

                continue;
            }
        }
        else if (word == "}")
        {
            --depth;
            if (depth < 0)
            {
                return {};
            }
        }

        if (depth == 0)
        {
            continue;
        }

        if (needs_number)
        {
            std::int32_t number{};
            if (std::from_chars(word.data(), word.data() + word.size(), number).ec != std::errc{})
            {
                return {};
            }

            needs_number = false;

            continue;
        }

        presets.back().settings += word;
        presets.back().settings += ' ';
    }

    if (depth != 0 || presets.empty())
    {
        return {};
    }

    return presets;
}

bool is_supported(const FilePreset &preset)
{
    std::vector<std::string_view> words{};
    for (auto &&part : std::views::split(std::string_view{preset.settings}, ' '))
    {
        if (!part.empty())
        {
            words.emplace_back(part);
        }
    }

    auto is_number = [](std::string_view word)
    {
        auto number = read_number(word);

        return number && std::isfinite(number.value());
    };

    // The type, then six numbers.
    constexpr std::size_t HEADER_SIZE = 7;
    if (words.size() < HEADER_SIZE || !std::ranges::all_of(words.begin() + 1, words.begin() + HEADER_SIZE, is_number))
    {
        return false;
    }

    struct PresetType
    {
        std::string_view name{};
        std::ptrdiff_t   min_effects{};
        std::ptrdiff_t   max_effects{};
    };

    constexpr auto TYPES = std::to_array<PresetType>({
        {.name = "SIMPLE", .min_effects = 1, .max_effects = 1},
        {.name = "LINEAR", .min_effects = 1, .max_effects = 5},
        {.name = "PARALLEL2", .min_effects = 2, .max_effects = 2},
        {.name = "PARALLEL4", .min_effects = 4, .max_effects = 4},
        {.name = "PARALLEL5", .min_effects = 5, .max_effects = 5},
        {.name = "FEEDBACK", .min_effects = 5, .max_effects = 5},
        {.name = "FEEDBACK3", .min_effects = 3, .max_effects = 3},
        {.name = "FEEDBACK4", .min_effects = 4, .max_effects = 4},
        {.name = "MOD1", .min_effects = 4, .max_effects = 4},
        {.name = "MOD2", .min_effects = 2, .max_effects = 2},
        {.name = "MOD3", .min_effects = 3, .max_effects = 3},
    });

    constexpr std::array EFFECTS{"0"sv, "NULL"sv, "DLY"sv, "RVA"sv, "FLT"sv, "CRS"sv, "PTC"sv, "ENV"sv, "LFO"sv, "EFO"sv, "MDY"sv, "DFR"sv, "AMP"sv};
    constexpr std::array WORDS{
        "LP"sv,      "HP"sv,      "BP"sv,      "LO"sv,           "MED"sv,        "HI"sv,  "VHI"sv, "PLAIN"sv, "ALLPASS"sv,
        "LOWPASS"sv, "DLINEAR"sv, "FLINEAR"sv, "LOWPASS_4TAP"sv, "PLAIN_4TAP"sv, "SIN"sv, "TRI"sv, "SQR"sv,   "SAW"sv,
        "RND"sv,     "LOG_IN"sv,  "LOG_OUT"sv, "LIN_IN"sv,       "LIN_OUT"sv,    "LIN"sv, "EXP"sv,
    };

    constexpr std::ptrdiff_t MAX_VALUES = 16;
    std::ptrdiff_t           effect_count{};
    for (auto word = words.begin() + HEADER_SIZE; word != words.end(); ++effect_count)
    {
        auto end = std::find(word, words.end(), "}");
        if (*word != "{" || end == words.end() || end - word < 2 || end - word - 2 > MAX_VALUES)
        {
            return false;
        }

        // The engine turns every word it knows into a number, so the games also use words like `LINEAR` as values.
        auto is_value = [&](std::string_view value)
        { return is_number(value) || std::ranges::contains(WORDS, value) || std::ranges::contains(TYPES, value, &PresetType::name); };
        if (!std::ranges::contains(EFFECTS, *(word + 1)) || !std::all_of(word + 2, end, is_value))
        {
            return false;
        }

        word = end + 1;
    }

    auto type = std::ranges::find(TYPES, words.front(), &PresetType::name);

    return type != TYPES.end() && effect_count >= type->min_effects && effect_count <= type->max_effects;
}

std::uint64_t fingerprint(const FilePreset &preset)
{
    std::string text{};
    for (auto &&part : std::views::split(std::string_view{preset.settings}, ' '))
    {
        std::string_view word{part};
        if (word.empty())
        {
            continue;
        }

        text        += text.empty() ? "" : " ";
        auto number  = read_number(word);
        if (number)
        {
            text += std::format("{:08x}", std::bit_cast<std::uint32_t>(number.value()));

            continue;
        }

        for (auto &&character : word)
        {
            text += character >= 'a' && character <= 'z' ? (char)(character - 'a' + 'A') : character;
        }
    }

    // 64-bit FNV-1a. `std::hash` can change between compilers, and projects store this.
    std::uint64_t hash = 0xCBF29CE484222325;
    for (auto &&character : text)
    {
        hash = (hash ^ (std::uint8_t)character) * 0x100000001B3;
    }

    return hash;
}

} // namespace source_dsp
