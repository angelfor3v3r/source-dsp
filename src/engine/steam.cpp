#include "steam.hpp"

#include "utility.hpp"

#include <vdf_parser.hpp>

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>
#include <Windows.h>

namespace source_dsp
{

namespace
{

constexpr auto NO_STEAM = "Steam isn't installed.";

// Only this depends on the system.
std::optional<std::filesystem::path> find_steam() noexcept
{
    wchar_t steam_path[MAX_PATH]{};
    DWORD   steam_path_bytes = sizeof(steam_path);
    if (RegGetValue(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr, steam_path, &steam_path_bytes)
        != ERROR_SUCCESS)
    {
        return {};
    }

    return steam_path;
}

auto damaged(const std::filesystem::path &path) noexcept
{
    return std::format("`{}` is damaged.", file_name(path));
}

std::expected<vdf::Object, std::string> read_vdf(const std::filesystem::path &path)
{
    // `vdf::parse_file` throws when it can't open a file, so read it here.
    auto text = read_file(path);
    if (!text)
    {
        return std::unexpected{std::move(text.error())};
    }

    auto result = vdf::parse_str(text.value());
    if (!result)
    {
        return std::unexpected{damaged(path)};
    }

    return std::move(result.value());
}

// The parser keeps escapes, so a path still has two backslashes for each one.
std::filesystem::path to_path(std::string_view value)
{
    std::string path{};
    for (std::size_t i{}; i < value.size(); ++i)
    {
        if (value[i] == '\\' && i + 1 < value.size())
        {
            ++i;
        }

        path += value[i];
    }

    return convert_text<std::filesystem::path::string_type>(path);
}

// Steam also has a manifest for games that aren't installed, like one that never finished downloading or one that another game needs parts of.
bool is_installed(std::string_view state_flags) noexcept
{
    constexpr std::uint32_t FULLY_INSTALLED = 4;
    constexpr std::uint32_t SHARED_ONLY     = 64;
    std::uint32_t           flags{};
    std::from_chars(state_flags.data(), state_flags.data() + state_flags.size(), flags);

    return (flags & (FULLY_INSTALLED | SHARED_ONLY)) == FULLY_INSTALLED;
}

// The types of values in Steam's binary files.
enum class BinaryType : std::uint8_t
{
    Object = 0,
    Text,
    Number,
    BigNumber = 7,
    End,
};

// Adds the apps of one package. As text, its values would be `"<number>" { "appids" { "0" "440" } }`.
bool read_package(ByteReader &reader, std::set<std::uint32_t> &apps)
{
    std::vector<std::string_view> path{};
    while (reader.is_valid())
    {
        auto type = reader.read<BinaryType>();
        if (type == BinaryType::End)
        {
            if (path.empty())
            {
                return reader.is_valid();
            }

            path.pop_back();

            continue;
        }

        auto name = reader.read_text();
        switch (type)
        {
        case BinaryType::Object:
        {
            path.emplace_back(name);

            break;
        }

        case BinaryType::Text:
        {
            reader.read_text();

            break;
        }

        case BinaryType::Number:
        {
            auto number = reader.read<std::uint32_t>();
            if (path.size() == 2 && path.back() == "appids" && reader.is_valid())
            {
                apps.emplace(number);
            }

            break;
        }

        case BinaryType::BigNumber:
        {
            reader.read<std::uint64_t>();

            break;
        }

        default: return false;
        }
    }

    return false;
}

} // namespace

std::expected<std::filesystem::path, GameError> find_steam_app(std::uint32_t app_id)
{
    auto steam_directory = find_steam();
    if (!steam_directory)
    {
        return std::unexpected{GameError{.message = NO_STEAM, .is_missing = true}};
    }

    return find_steam_app(app_id, steam_directory.value());
}

std::expected<std::filesystem::path, GameError> find_steam_app(std::uint32_t app_id, const std::filesystem::path &steam_directory)
{
    auto list_path = steam_directory / "steamapps" / "libraryfolders.vdf";
    auto list      = read_vdf(list_path);
    if (!list)
    {
        return std::unexpected{GameError{.message = std::move(list.error())}};
    }

    // Steam's own folder is always in here.
    auto &libraries = list.value()["libraryfolders"].kvs;
    if (libraries.empty())
    {
        return std::unexpected{GameError{.message = damaged(list_path)}};
    }

    // A game can leave a broken file behind in one library and still work in another.
    std::string problem{};
    for (auto &&library : std::views::values(libraries))
    {
        auto            apps          = to_path(library["path"].value) / "steamapps";
        auto            manifest_path = apps / std::format("appmanifest_{}.acf", app_id);
        std::error_code error{};
        if (!std::filesystem::exists(manifest_path, error))
        {
            continue;
        }

        auto manifest = read_vdf(manifest_path);
        if (!manifest)
        {
            problem = std::move(manifest.error());

            continue;
        }

        auto folder = to_path(manifest.value()["AppState"]["installdir"].value);
        if (folder.empty())
        {
            problem = damaged(manifest_path);

            continue;
        }

        auto path = apps / "common" / folder;
        if (is_installed(manifest.value()["AppState"]["StateFlags"].value) && std::filesystem::is_directory(path, error))
        {
            return path;
        }
    }

    if (!problem.empty())
    {
        return std::unexpected{GameError{.message = std::move(problem)}};
    }

    return std::unexpected{GameError{.message = std::format("Steam app {} isn't installed.", app_id), .is_missing = true}};
}

std::expected<std::set<std::uint32_t>, std::string> find_owned_apps()
{
    auto steam_directory = find_steam();
    if (!steam_directory)
    {
        return std::unexpected{NO_STEAM};
    }

    return read_file(steam_directory.value() / "appcache" / "packageinfo.vdf").and_then([](auto &&file) { return read_owned_apps(file); });
}

std::expected<std::set<std::uint32_t>, std::string> read_owned_apps(std::string_view file)
{
    constexpr std::uint32_t OLD_VERSION = 0x06565527;
    constexpr std::uint32_t VERSION     = 0x06565528;
    ByteReader              reader{file};
    auto                    version = reader.read<std::uint32_t>();
    if (version != VERSION && version != OLD_VERSION)
    {
        return std::unexpected{"This plugin doesn't know this version of Steam's `packageinfo.vdf`."};
    }

    // Which Steam it's for. It's always the public one.
    reader.read<std::uint32_t>();

    // Each package starts with its number, a hash of 20 bytes and the number of its last change. Version 40 added a token.
    constexpr std::uint32_t LAST_PACKAGE = 0xFFFFFFFF;
    constexpr std::size_t   HEADER_SIZE  = 20 + sizeof(std::uint32_t);

    std::set<std::uint32_t> apps{};
    while (reader.read<std::uint32_t>() != LAST_PACKAGE)
    {
        reader.read_bytes(HEADER_SIZE + (version == VERSION ? sizeof(std::uint64_t) : 0));
        if (!read_package(reader, apps))
        {
            return std::unexpected{damaged("packageinfo.vdf")};
        }
    }

    return apps;
}

std::expected<std::filesystem::path, GameError> find_engine_directory()
{
    auto steam_directory = find_steam();
    if (!steam_directory)
    {
        return std::unexpected{GameError{.message = NO_STEAM, .is_missing = true}};
    }

    return find_engine_directory(steam_directory.value());
}

std::expected<std::filesystem::path, GameError> find_engine_directory(const std::filesystem::path &steam_directory)
{
    auto base = find_steam_app(TEAM_FORTRESS_2_APP_ID, steam_directory);
    if (!base)
    {
        auto sdk = find_steam_app(SOURCE_SDK_APP_ID, steam_directory);

        // If neither works, a broken one says more than a missing one.
        if (sdk || base.error().is_missing)
        {
            base = std::move(sdk);
        }
    }

    return base.transform([](auto &&folder) { return folder / "bin" / "x64"; });
}

} // namespace source_dsp
