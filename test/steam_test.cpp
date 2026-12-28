// These use a made-up Steam folder, so they don't need Steam.

#include "engine/steam.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <set>
#include <string>
#include <string_view>
#include <system_error>

using namespace source_dsp;
using namespace std::string_literals;

namespace
{

constexpr auto MANIFEST = R"("AppState" { "StateFlags" "4" "installdir" "Game" })";

class SteamTest : public testing::Test
{
protected:
    void SetUp() override
    {
        m_steam = std::filesystem::temp_directory_path() / "source-dsp-steam-test" / testing::UnitTest::GetInstance()->current_test_info()->name();
        std::filesystem::create_directories(m_steam / "steamapps");
        std::filesystem::create_directories(m_steam / "second" / "steamapps");

        // Steam writes UTF-8 with two backslashes for each one.
        std::string path{};
        for (auto &&letter : m_steam.u8string())
        {
            path.append(letter == u8'\\' ? 2 : 1, (char)letter);
        }

        write(
            m_steam / "steamapps" / "libraryfolders.vdf",
            std::format(R"("libraryfolders" {{ "0" {{ "path" "{0}" }} "1" {{ "path" "{0}/second" }} "2" {{ "path" "{0}/unplugged" }} }})", path)
        );
    }

    void TearDown() override
    {
        std::error_code error{};
        std::filesystem::remove_all(m_steam, error);
    }

    static void write(const std::filesystem::path &path, std::string_view contents) { std::ofstream{path, std::ios::binary} << contents; }

    std::filesystem::path m_steam{};
};

TEST_F(SteamTest, FindsGamesInEveryLibrary)
{
    auto apps = m_steam / "second" / "steamapps";
    write(apps / "appmanifest_1.acf", MANIFEST);
    std::filesystem::create_directories(apps / "common" / "Game");

    // What's left of an older install shouldn't get in the way.
    write(m_steam / "steamapps" / "appmanifest_1.acf", "");

    auto game = find_steam_app(1, m_steam);
    ASSERT_TRUE(game) << game.error().message;
    EXPECT_TRUE(std::filesystem::equivalent(game.value(), apps / "common" / "Game"));
}

TEST_F(SteamTest, KnowsWhenAGameIsJustMissing)
{
    auto game = find_steam_app(1, m_steam);
    ASSERT_FALSE(game);
    EXPECT_TRUE(game.error().is_missing);

    // Steam can keep the file after the game's folder is gone.
    write(m_steam / "steamapps" / "appmanifest_1.acf", MANIFEST);
    game = find_steam_app(1, m_steam);
    ASSERT_FALSE(game);
    EXPECT_TRUE(game.error().is_missing);
}

TEST_F(SteamTest, PrefersTeamFortressForTheEngine)
{
    auto install = [&](std::uint32_t app_id, std::string_view folder)
    {
        write(
            m_steam / "steamapps" / std::format("appmanifest_{}.acf", app_id),
            std::format(R"("AppState" {{ "StateFlags" "4" "installdir" "{}" }})", folder)
        );
        std::filesystem::create_directories(m_steam / "steamapps" / "common" / folder / "bin" / "x64");
    };

    auto directory = find_engine_directory(m_steam);
    ASSERT_FALSE(directory);
    EXPECT_TRUE(directory.error().is_missing);

    install(SOURCE_SDK_APP_ID, "SDK");
    directory = find_engine_directory(m_steam);
    ASSERT_TRUE(directory) << directory.error().message;
    EXPECT_TRUE(std::filesystem::equivalent(directory.value(), m_steam / "steamapps" / "common" / "SDK" / "bin" / "x64"));

    install(TEAM_FORTRESS_2_APP_ID, "TF2");
    directory = find_engine_directory(m_steam);
    ASSERT_TRUE(directory) << directory.error().message;
    EXPECT_TRUE(std::filesystem::equivalent(directory.value(), m_steam / "steamapps" / "common" / "TF2" / "bin" / "x64"));
}

// Someone without Half-Life 2 had its manifest and its folder, so the plugin said that one of its files was missing.
TEST_F(SteamTest, OnlyFindsGamesThatAreFullyInstalled)
{
    struct Case
    {
        std::string_view flags{};
        bool             is_installed{};
    };

    // In order: nothing, uninstalled, waiting for its first download, downloading it, and only there for another game. The last three are installed:
    // up to date, waiting for an update, and updating.
    constexpr auto CASES = std::to_array<Case>({
        {.flags = ""},
        {.flags = "1"},
        {.flags = "2"},
        {.flags = "1026"},
        {.flags = "68"},
        {.flags = "4", .is_installed = true},
        {.flags = "518", .is_installed = true},
        {.flags = "1030", .is_installed = true},
    });

    std::filesystem::create_directories(m_steam / "steamapps" / "common" / "Game");
    for (auto &&state : CASES)
    {
        SCOPED_TRACE(state.flags);
        write(m_steam / "steamapps" / "appmanifest_1.acf", std::format(R"("AppState" {{ "StateFlags" "{}" "installdir" "Game" }})", state.flags));
        auto game = find_steam_app(1, m_steam);
        EXPECT_EQ(game.has_value(), state.is_installed);
        EXPECT_TRUE(game || game.error().is_missing);
    }
}

TEST_F(SteamTest, SaysWhichFileIsBroken)
{
    for (auto &&contents : {"", R"("AppState" {)", R"("AppState" { "appid" "1" })"})
    {
        SCOPED_TRACE(contents);
        write(m_steam / "steamapps" / "appmanifest_1.acf", contents);
        auto game = find_steam_app(1, m_steam);
        ASSERT_FALSE(game);
        EXPECT_FALSE(game.error().is_missing);
        EXPECT_EQ(game.error().message, "`appmanifest_1.acf` is damaged.");
    }

    auto list = m_steam / "steamapps" / "libraryfolders.vdf";
    write(list, "");
    auto game = find_steam_app(1, m_steam);
    ASSERT_FALSE(game);
    EXPECT_FALSE(game.error().is_missing);
    EXPECT_EQ(game.error().message, "`libraryfolders.vdf` is damaged.");

    std::filesystem::remove(list);
    game = find_steam_app(1, m_steam);
    ASSERT_FALSE(game);
    EXPECT_FALSE(game.error().is_missing);
    EXPECT_TRUE(game.error().message.starts_with("Couldn't open `libraryfolders.vdf`: ")) << game.error().message;
}

TEST_F(SteamTest, SkipsLibrariesWithABrokenPath)
{
    // UTF-8 never has this byte.
    write(m_steam / "steamapps" / "libraryfolders.vdf", "\"libraryfolders\" { \"0\" { \"path\" \"C:/a\xFF\" } }");

    auto game = find_steam_app(1, m_steam);
    ASSERT_FALSE(game);
    EXPECT_TRUE(game.error().is_missing);
}

// Two packages with one app each. The numbers outside of `appids` aren't apps.
auto make_packages()
{
    auto number  = [](std::uint32_t value) noexcept { return std::string{(const char *)&value, sizeof(value)}; };
    auto package = [&](std::uint32_t id, std::uint32_t app)
    {
        return number(id)
             + std::string(32, '\1')
             + "\0"s
             + std::to_string(id)
             + "\0"s //
             + "\2packageid\0"s
             + number(id)
             + "\1name\0text\0"s
             + "\7token\0"s
             + number(1)
             + number(2) //
             + "\0appids\0\0020\0"s
             + number(app)
             + "\x08"s
             + "\0depotids\0\0020\0"s
             + number(441)
             + "\x08\x08\x08"s;
    };

    return number(0x06565528) + number(1) + package(7, 320) + package(35, 130) + number(0xFFFFFFFF);
}

TEST(SteamPackageTest, FindsOwnedApps)
{
    auto apps = read_owned_apps(make_packages());
    ASSERT_TRUE(apps) << apps.error();
    EXPECT_EQ(apps.value(), (std::set<std::uint32_t>{130, 320}));
}

// Steam can be writing the file at the same time, or change how it looks.
TEST(SteamPackageTest, RejectsDamagedFiles)
{
    auto packages = make_packages();
    for (std::size_t size{}; size < packages.size(); ++size)
    {
        ASSERT_FALSE(read_owned_apps(std::string_view{packages}.substr(0, size))) << size;
    }

    packages[0] = '\x29';
    EXPECT_FALSE(read_owned_apps(packages));
}

} // namespace
