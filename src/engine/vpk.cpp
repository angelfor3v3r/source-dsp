#include "vpk.hpp"

#include "utility.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace source_dsp
{

namespace
{

constexpr std::uint32_t VPK_SIGNATURE           = 0x55AA1234;
constexpr std::uint16_t VPK_STORED_IN_DIRECTORY = 0x7FFF;
constexpr std::size_t   VPK_HEADER_BYTES_V1     = 12;
constexpr std::size_t   VPK_HEADER_BYTES_V2     = 28;

struct Entry
{
    std::string_view preload{};
    std::uint16_t    archive{};
    std::uint32_t    offset{};
    std::uint32_t    size{};
};

// Returns nothing if the tree is damaged.
std::optional<Entry> read_entry(ByteReader &tree)
{
    // A checksum.
    tree.read<std::uint32_t>();

    auto  preload_size = tree.read<std::uint16_t>();
    Entry entry{};
    entry.archive = tree.read<std::uint16_t>();
    entry.offset  = tree.read<std::uint32_t>();
    entry.size    = tree.read<std::uint32_t>();

    // Always the same, to mark the end.
    tree.read<std::uint16_t>();

    entry.preload = tree.read_bytes(preload_size);

    return tree.is_valid() ? std::optional{entry} : std::nullopt;
}

// Goes over the files until `visitor` returns true. The tree is grouped by extension, then folder, then file name. An empty string ends each level.
template <class Visitor>
void visit_entries(ByteReader tree, Visitor visitor)
{
    for (auto extension = tree.read_text(); !extension.empty(); extension = tree.read_text())
    {
        for (auto folder = tree.read_text(); !folder.empty(); folder = tree.read_text())
        {
            for (auto file = tree.read_text(); !file.empty(); file = tree.read_text())
            {
                auto entry = read_entry(tree);
                if (!entry || visitor(std::format("{}/{}.{}", folder, file, extension), entry.value()))
                {
                    return;
                }
            }
        }
    }
}

// The `_dir.vpk` file, which says where everything is.
struct Directory
{
    std::string contents{};
    std::size_t tree_start{};
    std::size_t data_start{};

    auto tree() const { return ByteReader{std::string_view{contents}.substr(tree_start, data_start - tree_start)}; }
};

std::expected<Directory, std::string> read_directory(const std::filesystem::path &archive)
{
    auto directory = read_file(archive);
    if (!directory)
    {
        return std::unexpected{std::move(directory.error())};
    }

    ByteReader header{directory.value()};
    auto       signature = header.read<std::uint32_t>();
    auto       version   = header.read<std::uint32_t>();
    auto       tree_size = header.read<std::uint32_t>();
    if (!header.is_valid() || signature != VPK_SIGNATURE || (version != 1 && version != 2))
    {
        return std::unexpected{std::format("`{}` isn't a readable VPK file.", file_name(archive))};
    }

    auto data_start = (version == 1 ? VPK_HEADER_BYTES_V1 : VPK_HEADER_BYTES_V2) + tree_size;
    if (directory->size() < data_start)
    {
        return std::unexpected{std::format("`{}` is cut short.", file_name(archive))};
    }

    return Directory{.contents = std::move(directory.value()), .tree_start = data_start - tree_size, .data_start = data_start};
}

std::expected<std::string, std::string> read_contents(const std::filesystem::path &archive, const Directory &directory, const Entry &entry)
{
    std::string contents{entry.preload};
    if (entry.size == 0)
    {
        return contents;
    }

    auto          data_path   = archive;
    std::uint64_t data_offset = entry.offset;
    if (entry.archive == VPK_STORED_IN_DIRECTORY)
    {
        data_offset += directory.data_start;
    }
    else
    {
        // `name_dir.vpk` keeps its data in `name_000.vpk`, `name_001.vpk` and so on.
        auto stem = archive.stem().native();
        stem.resize(stem.size() - std::string_view{"dir"}.size());
        data_path.replace_filename(stem);
        data_path += std::format("{:03}.vpk", entry.archive);
    }

    auto data = read_file(data_path, data_offset, entry.size);
    if (!data)
    {
        return data;
    }

    return contents + data.value();
}

} // namespace

std::expected<std::string, std::string> read_vpk_file(const std::filesystem::path &archive, std::string_view name)
{
    auto directory = read_directory(archive);
    if (!directory)
    {
        return std::unexpected{std::move(directory.error())};
    }

    std::optional<Entry> found{};
    visit_entries(
        directory->tree(),
        [&](std::string_view entry_name, const Entry &entry)
        {
            if (entry_name == name)
            {
                found = entry;
            }

            return found.has_value();
        }
    );
    if (!found)
    {
        return std::unexpected{std::format("`{}` isn't in `{}`.", name, file_name(archive))};
    }

    return read_contents(archive, directory.value(), found.value());
}

std::expected<std::map<std::string, std::string>, std::string>
read_vpk_files(const std::filesystem::path &archive, std::string_view prefix, std::string_view suffix)
{
    auto directory = read_directory(archive);
    if (!directory)
    {
        return std::unexpected{std::move(directory.error())};
    }

    std::map<std::string, std::string> files{};
    std::string                        error{};
    visit_entries(
        directory->tree(),
        [&](std::string_view name, const Entry &entry)
        {
            if (name.starts_with(prefix) && name.ends_with(suffix))
            {
                auto contents = read_contents(archive, directory.value(), entry);
                if (!contents)
                {
                    error = std::move(contents.error());

                    return true;
                }

                files.emplace(name, std::move(contents.value()));
            }

            return false;
        }
    );
    if (!error.empty())
    {
        return std::unexpected{std::move(error)};
    }

    return files;
}

} // namespace source_dsp
