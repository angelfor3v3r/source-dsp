#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <set>
#include <string>
#include <string_view>

namespace source_dsp
{

constexpr std::uint32_t HALF_LIFE_APP_ID             = 70;
constexpr std::uint32_t HALF_LIFE_2_APP_ID           = 220;
constexpr std::uint32_t COUNTER_STRIKE_SOURCE_APP_ID = 240;
constexpr std::uint32_t TEAM_FORTRESS_2_APP_ID       = 440;
constexpr std::uint32_t PORTAL_2_APP_ID              = 620;
constexpr std::uint32_t COUNTER_STRIKE_2_APP_ID      = 730;
constexpr std::uint32_t GARRYS_MOD_APP_ID            = 4000;
constexpr std::uint32_t INSURGENCY_APP_ID            = 222880;
constexpr std::uint32_t SOURCE_SDK_APP_ID            = 243750;
constexpr std::uint32_t DAY_OF_INFAMY_APP_ID         = 447820;
constexpr std::uint32_t HALF_LIFE_ALYX_APP_ID        = 546560;
constexpr std::uint32_t DEADLOCK_APP_ID              = 1422450;
constexpr std::uint32_t MOMENTUM_MOD_APP_ID          = 669270;
constexpr std::uint32_t MOMENTUM_MOD_PLAYTEST_APP_ID = 1802710;

// Why a game can't be used.
struct GameError
{
    std::string message{};

    // Whether the game just isn't installed. If this is false, something is wrong with it.
    bool is_missing{};
};

// Finds the folder a game is installed in, across all Steam libraries.
[[nodiscard]] std::expected<std::filesystem::path, GameError> find_steam_app(std::uint32_t app_id);
[[nodiscard]] std::expected<std::filesystem::path, GameError> find_steam_app(std::uint32_t app_id, const std::filesystem::path &steam_directory);

// Finds every app that the Steam accounts on this PC have, even if it was never installed. Steam keeps this list in a file, so there's no login.
[[nodiscard]] std::expected<std::set<std::uint32_t>, std::string> find_owned_apps();

// Reads Steam's `packageinfo.vdf`.
[[nodiscard]] std::expected<std::set<std::uint32_t>, std::string> read_owned_apps(std::string_view file);

// Finds the folder with the 64-bit `engine.dll`. It's Team Fortress 2's, or the Source SDK's when the game isn't installed.
[[nodiscard]] std::expected<std::filesystem::path, GameError> find_engine_directory();
[[nodiscard]] std::expected<std::filesystem::path, GameError> find_engine_directory(const std::filesystem::path &steam_directory);

} // namespace source_dsp
