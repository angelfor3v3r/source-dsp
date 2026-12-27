#pragma once

#include <expected>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>

namespace source_dsp
{

// Reads one file from a Valve package. `archive` is the `_dir.vpk` file and `name` uses forward slashes.
[[nodiscard]] std::expected<std::string, std::string> read_vpk_file(const std::filesystem::path &archive, std::string_view name);

// Reads every file whose name starts and ends like this, and returns them by name.
[[nodiscard]] std::expected<std::map<std::string, std::string>, std::string>
read_vpk_files(const std::filesystem::path &archive, std::string_view prefix, std::string_view suffix);

} // namespace source_dsp
