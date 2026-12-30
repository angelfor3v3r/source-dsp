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

} // namespace

std::expected<Vpk, std::string> Vpk::open(const std::filesystem::path &path)
{
    auto directory = read_file(path);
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
        return std::unexpected{std::format("`{}` isn't a readable VPK file.", file_name(path))};
    }

    auto data_start = (version == 1 ? VPK_HEADER_BYTES_V1 : VPK_HEADER_BYTES_V2) + tree_size;
    if (directory->size() < data_start)
    {
        return std::unexpected{std::format("`{}` is cut short.", file_name(path))};
    }

    Vpk vpk{};
    vpk.m_path       = path;
    vpk.m_directory  = std::move(directory.value());
    vpk.m_tree_start = data_start - tree_size;
    vpk.m_data_start = data_start;

    return vpk;
}

template <class Visitor>
void Vpk::visit(Visitor visitor) const
{
    ByteReader tree{std::string_view{m_directory}.substr(m_tree_start, m_data_start - m_tree_start)};

    // There can be hundreds of thousands of names, so they all share one string.
    std::string name{};

    // The tree is grouped by extension, then folder, then file name. An empty string ends each level.
    for (auto extension = tree.read_text(); !extension.empty(); extension = tree.read_text())
    {
        for (auto folder = tree.read_text(); !folder.empty(); folder = tree.read_text())
        {
            for (auto file = tree.read_text(); !file.empty(); file = tree.read_text())
            {
                auto entry = read_entry(tree);
                name.assign(folder).append("/").append(file).append(".").append(extension);
                if (!entry || visitor(name, entry.value()))
                {
                    return;
                }
            }
        }
    }
}

std::expected<std::string, std::string> Vpk::read(std::string_view name) const
{
    std::optional<Entry> found{};
    visit(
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
        return std::unexpected{std::format("`{}` isn't in `{}`.", name, file_name(m_path))};
    }

    return read_contents(found.value());
}

std::expected<std::map<std::string, std::string>, std::string> Vpk::read_all(std::string_view prefix, std::string_view suffix) const
{
    std::map<std::string, std::string> files{};
    std::string                        error{};
    visit(
        [&](std::string_view name, const Entry &entry)
        {
            if (name.starts_with(prefix) && name.ends_with(suffix))
            {
                auto contents = read_contents(entry);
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

std::optional<Vpk::Entry> Vpk::read_entry(ByteReader &tree)
{
    // Skip the checksum.
    tree.read<std::uint32_t>();

    auto  preload_size = tree.read<std::uint16_t>();
    Entry entry{};
    entry.archive = tree.read<std::uint16_t>();
    entry.offset  = tree.read<std::uint32_t>();
    entry.size    = tree.read<std::uint32_t>();

    // Always the same, to mark the end.
    tree.read<std::uint16_t>();

    entry.preload = tree.read_bytes(preload_size);

    if (!tree.is_valid())
    {
        return {};
    }

    return entry;
}

std::expected<std::string, std::string> Vpk::read_contents(const Entry &entry) const
{
    std::string contents{entry.preload};
    if (entry.size == 0)
    {
        return contents;
    }

    auto          data_path   = m_path;
    std::uint64_t data_offset = entry.offset;
    if (entry.archive == VPK_STORED_IN_DIRECTORY)
    {
        data_offset += m_data_start;
    }
    else
    {
        // `name_dir.vpk` keeps its data in `name_000.vpk`, `name_001.vpk` and so on.
        std::filesystem::path suffix{"_dir"};
        auto                  stem = m_path.stem().native();
        if (!stem.ends_with(suffix.native()))
        {
            return std::unexpected{std::format("The name of `{}` should end with `_dir`.", file_name(m_path))};
        }

        stem.resize(stem.size() - suffix.native().size());
        data_path.replace_filename(stem);
        data_path += std::format("_{:03}.vpk", entry.archive);
    }

    auto data = read_file(data_path, data_offset, entry.size);
    if (!data)
    {
        return data;
    }

    return contents + data.value();
}

} // namespace source_dsp
