#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace source_dsp
{

struct FilePreset
{
    // Only Source 2 names its presets.
    std::string name{};

    // Everything after the number and name, with a space after every word and bracket.
    std::string settings{};
};

// Reads a `dsp_presets.txt` file. The numbers in it are skipped, so an update can leave gaps or change their order.
std::optional<std::vector<FilePreset>> parse_presets(std::string_view source);

// Returns false if the engine doesn't know a word in the preset, or if it has the wrong number of effects or values, which can crash it.
bool is_supported(const FilePreset &preset);

// Stays the same when only the spacing, the comments, upper and lower case or the way a number is written changes.
std::uint64_t fingerprint(const FilePreset &preset);

} // namespace source_dsp
