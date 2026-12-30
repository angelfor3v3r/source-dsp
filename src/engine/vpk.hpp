#pragma once

#include "utility.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace source_dsp
{

// A Valve package. The names of its files use forward slashes.
class Vpk
{
public:
    // `path` is the `_dir.vpk` file, which says where everything is. That file can be big, so keep the package around to read more than one of its
    // files.
    [[nodiscard]] static std::expected<Vpk, std::string> open(const std::filesystem::path &path);

    [[nodiscard]] std::expected<std::string, std::string> read(std::string_view name) const;

    // Reads every file whose name starts and ends like this, and returns them by name.
    [[nodiscard]] std::expected<std::map<std::string, std::string>, std::string> read_all(std::string_view prefix, std::string_view suffix) const;

private:
    struct Entry
    {
        std::string_view preload{};
        std::uint16_t    archive{};
        std::uint32_t    offset{};
        std::uint32_t    size{};
    };

    // Returns nothing if the tree is damaged.
    static std::optional<Entry> read_entry(ByteReader &tree);

    // Goes over the files until `visitor` returns true.
    template <class Visitor>
    void visit(Visitor visitor) const;

    std::expected<std::string, std::string> read_contents(const Entry &entry) const;

    std::filesystem::path m_path{};
    std::string           m_directory{};
    std::size_t           m_tree_start{};
    std::size_t           m_data_start{};
};

} // namespace source_dsp
