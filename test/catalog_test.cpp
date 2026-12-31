// These change the preset file of Team Fortress 2 like an update could, so they skip without the game.

#include "effect/catalog.hpp"
#include "effect/preset_values.hpp"
#include "effect/presets.hpp"
#include "engine/engine.hpp"
#include "engine/preset_file.hpp"
#include "engine/steam.hpp"
#include "engine/vpk.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace source_dsp;

namespace
{

constexpr std::size_t TUNNEL_LARGE       = 6;
constexpr std::size_t TUNNEL_LARGE_INDEX = 7;

constexpr auto NEW_SETTINGS = "LINEAR 0.2 0.7 0 0 80 0.5 { DLY PLAIN 123 0.5 1 LP 3000 0 LO 0 0 0 } ";

class CatalogTest : public testing::Test
{
protected:
    void SetUp() override
    {
        auto folder = find_steam_app(TEAM_FORTRESS_2_APP_ID);
        if (!folder && folder.error().is_missing)
        {
            GTEST_SKIP() << folder.error().message;
        }

        ASSERT_TRUE(folder) << folder.error().message;

        m_bin_directory = folder.value() / "bin" / "x64";
        auto text = Vpk::open(folder.value() / "tf" / "tf2_misc_dir.vpk").and_then([](auto &&vpk) { return vpk.read("scripts/dsp_presets.txt"); });
        ASSERT_TRUE(text) << text.error();
        auto presets = parse_presets(text.value());
        ASSERT_TRUE(presets);
        m_presets = std::move(presets.value());

        ASSERT_EQ(KNOWN_PRESETS[TUNNEL_LARGE].name, "Tunnel Large");
        ASSERT_EQ(KNOWN_PRESETS[TUNNEL_LARGE].index, (std::int32_t)TUNNEL_LARGE_INDEX);
    }

    static auto to_text(const std::vector<FilePreset> &presets) noexcept
    {
        std::string text{};
        for (std::size_t i{}; i < presets.size(); ++i)
        {
            text += std::format("{{ {} {}}}\n", i, presets[i].settings);
        }

        return text;
    }

    // The engine's presets come from Team Fortress 2's file when it's installed, which also has a few of its own.
    static auto to_files(const std::vector<FilePreset> &presets) noexcept
    {
        GameFiles files{};
        files[(std::size_t)PresetGame::Source].text        = to_text(presets);
        files[(std::size_t)PresetGame::TeamFortress2].text = to_text(presets);

        return files;
    }

    Catalog scan(const std::vector<FilePreset> &presets, std::string counter_strike_2 = {}) const
    {
        auto files = to_files(presets);
        if (!counter_strike_2.empty())
        {
            files[(std::size_t)PresetGame::CounterStrike2].text = std::move(counter_strike_2);
        }

        return {files, m_bin_directory};
    }

    static auto count_listed(const Catalog &catalog) noexcept
    {
        std::size_t count{};
        for (std::size_t i{}; i < PRESET_SLOT_COUNT; ++i)
        {
            count += catalog[i].is_available && catalog[i].is_listed ? 1 : 0;
        }

        return count;
    }

    std::filesystem::path   m_bin_directory{};
    std::vector<FilePreset> m_presets{};
};

} // namespace

TEST(PresetFileTest, FingerprintIgnoresHowItsWritten)
{
    auto presets = parse_presets(R"(
        { 0 LINEAR 0.2 { DLY 1 } } // A comment with a { in it.
        { 5 "core.some.name" linear .20{DLY 1.0}}
        { 6 LINEAR 0.2 { DLY 2 } }
    )");
    ASSERT_TRUE(presets);
    ASSERT_EQ(presets->size(), 3u);
    EXPECT_EQ(presets.value()[1].name, "core.some.name");
    EXPECT_EQ(fingerprint(presets.value()[0]), fingerprint(presets.value()[1]));
    EXPECT_NE(fingerprint(presets.value()[0]), fingerprint(presets.value()[2]));

    EXPECT_FALSE(parse_presets("{ 0 LINEAR { DLY 1 }"));
    EXPECT_FALSE(parse_presets("{ 0 LINEAR } }"));
    EXPECT_FALSE(parse_presets(""));
}

// Installing or removing a game can hand its presets over to another one.
TEST_F(CatalogTest, KeepsChangesWhenAnotherGameHasThePreset)
{
    auto text                                     = std::format("{{ 0 {}}}\n", NEW_SETTINGS);
    auto files                                    = to_files(m_presets);
    files[(std::size_t)PresetGame::Deadlock].text = text;
    Catalog before{files, m_bin_directory};

    files[(std::size_t)PresetGame::CounterStrike2].text = text;
    Catalog after{files, m_bin_directory};

    auto &old_preset = before[KNOWN_PRESETS.size()];
    ASSERT_EQ(old_preset.identity.game, PresetGame::Deadlock);

    auto found = after.find(old_preset.identity);
    ASSERT_NE(found.slot, 0u);
    EXPECT_EQ(found.message, "");

    auto &new_preset = after[found.slot];
    ASSERT_EQ(new_preset.identity.game, PresetGame::CounterStrike2);

    auto changed      = old_preset.effects.values;
    changed.is_off[0] = true;
    std::vector<PresetEdit> edits{};
    store_edit(edits, old_preset, changed);

    auto  moved = clean_edits(after, edits);
    auto *kept  = find_edit(moved, new_preset);
    ASSERT_NE(kept, nullptr);
    EXPECT_EQ(*kept, changed);

    // It goes back the same way, and never replaces changes that the other game's preset has already.
    EXPECT_EQ(clean_edits(before, moved), edits);

    auto other      = changed;
    other.is_off[0] = false;
    other.is_off[1] = true;
    other.added[1]  = ProcessorType::Delay;
    other           = clean_values(new_preset.effects, other);
    store_edit(edits, new_preset, other);
    EXPECT_EQ(clean_edits(after, edits), edits);
}

TEST_F(CatalogTest, FollowsMovedPresets)
{
    auto before = scan(m_presets);
    ASSERT_EQ(before.error(), "");

    ASSERT_GT(m_presets.size(), 40u);

    auto moved = m_presets;
    moved.insert(moved.begin() + 1, FilePreset{.name = {}, .settings = NEW_SETTINGS});
    std::swap(moved[TUNNEL_LARGE_INDEX + 1], moved[40]);

    auto after = scan(moved);
    EXPECT_EQ(after[TUNNEL_LARGE].engine_preset, 40);
    for (std::size_t i{}; i < KNOWN_PRESETS.size(); ++i)
    {
        if (before[i].is_available)
        {
            EXPECT_TRUE(after[i].is_available) << before.label(i);
            EXPECT_EQ(after[i].identity, before[i].identity);
        }
    }

    auto found = after.find(before[TUNNEL_LARGE].identity);
    EXPECT_EQ(found.slot, TUNNEL_LARGE);
    EXPECT_EQ(found.message, "");

    // The new one gets a slot after the known ones.
    EXPECT_EQ(count_listed(after), count_listed(before) + 1);
    EXPECT_TRUE(after[KNOWN_PRESETS.size()].is_listed);
    EXPECT_EQ(after.label(KNOWN_PRESETS.size()), "Source: Preset 1");
}

TEST_F(CatalogTest, ReportsChangedAndRemovedPresets)
{
    auto before = scan(m_presets);

    auto changed                         = m_presets;
    changed[TUNNEL_LARGE_INDEX].settings = NEW_SETTINGS;

    auto after = scan(changed);
    auto found = after.find(before[TUNNEL_LARGE].identity);
    EXPECT_EQ(found.slot, TUNNEL_LARGE);
    EXPECT_EQ(found.message, "A game update changed how Tunnel Large sounds.");
    EXPECT_TRUE(after[TUNNEL_LARGE].is_listed);

    // The next preset moves into its place, but it still has its own settings.
    auto removed = m_presets;
    removed.erase(removed.begin() + TUNNEL_LARGE_INDEX);
    after = scan(removed);
    found = after.find(before[TUNNEL_LARGE].identity);
    EXPECT_EQ(found.slot, 0u);
    EXPECT_EQ(found.message, "Couldn't find a working Tunnel Large in Source.");
    EXPECT_FALSE(after[TUNNEL_LARGE].is_listed);
    EXPECT_EQ(after[TUNNEL_LARGE].engine_preset, 0);
    EXPECT_EQ(after[TUNNEL_LARGE + 1].identity, before[TUNNEL_LARGE + 1].identity);
}

// Insurgency and Day of Infamy share most of theirs, so either one has to get the right names without the other.
TEST_F(CatalogTest, NamesPresetsKnownFromAnotherGame)
{
    auto changed                         = m_presets;
    changed[TUNNEL_LARGE_INDEX].settings = NEW_SETTINGS;

    auto  catalog = scan(changed, to_text({m_presets[0], m_presets[TUNNEL_LARGE_INDEX]}));
    auto &shared  = catalog[KNOWN_PRESETS.size()];
    EXPECT_EQ(shared.identity.game, PresetGame::CounterStrike2);
    EXPECT_TRUE(shared.is_listed);
    EXPECT_EQ(catalog.label(KNOWN_PRESETS.size()), "Counter-Strike 2: Tunnel Large");
}

TEST_F(CatalogTest, HidesCopiesAndNumbersSameNames)
{
    // The first is a copy, the second sounds the same with another room mix, and the third does nothing.
    auto counter_strike = std::format(
        "{{ 0 \"core.copy\" {}}}\n{{ 1 \"core.other_copy\" LINEAR 0.3 0.7 0 0 80 0.5 {{ DLY PLAIN 123 0.5 1 LP 3000 0 LO 0 0 0 }} }}\n"
        "{{ 2 \"core.nothing\" LINEAR 0.2 0.7 0 0 80 0.5 {{ 0 0 0 0 }} }}\n"
        "{{ 3 \"core.big_hall\" LINEAR 0.2 0.7 0 0 80 0.5 {{ DLY PLAIN 200 0.5 1 LP 3000 0 LO 0 0 0 }} }}\n"
        "{{ 4 \"core.big_hall\" LINEAR 0.2 0.7 0 0 80 0.5 {{ DLY PLAIN 300 0.5 1 LP 3000 0 LO 0 0 0 }} }}\n",
        NEW_SETTINGS
    );
    auto presets = m_presets;
    presets.emplace_back(FilePreset{.name = {}, .settings = NEW_SETTINGS});

    auto                     catalog = scan(presets, counter_strike);
    std::vector<std::string> labels{};
    for (auto i = KNOWN_PRESETS.size(); i < PRESET_SLOT_COUNT; ++i)
    {
        if (catalog[i].is_listed)
        {
            labels.emplace_back(catalog.label(i));
        }
    }

    EXPECT_EQ(
        labels,
        (std::vector<std::string>{
            std::format("Source: {}", catalog[KNOWN_PRESETS.size()].identity.name), "Counter-Strike 2: Big Hall (1)", "Counter-Strike 2: Big Hall (2)"
        })
    );
}

// One broken preset shouldn't take the others with it, or crash the host.
TEST_F(CatalogTest, LeavesOutBrokenPresets)
{
    for (auto &&preset : m_presets)
    {
        EXPECT_TRUE(is_supported(preset)) << preset.settings;
    }

    auto before = scan(m_presets);

    // This is valid, but it needs more delays than the engine has.
    std::string heavy = "LINEAR 0.2 0.7 0 0 80 0.5 ";
    for (std::size_t i{}; i < 5; ++i)
    {
        heavy += "{ RVA 100 30 12 0.9 1.4 6000 1 4 3.48 0 0 0 0 0 0 0 } ";
    }

    ASSERT_TRUE(is_supported({.name = {}, .settings = heavy}));

    auto counter_strike = std::format(
        "{{ 0 \"core.unknown_effect\" LINEAR 0.2 0.7 0 0 80 0.5 {{ VERB 1 2 3 }} }}\n"
        "{{ 1 \"core.unknown_type\" SPIRAL 0.2 0.7 0 0 80 0.5 {{ AMP 0.5 0 0 0 }} }}\n"
        "{{ 2 \"core.missing_effects\" FEEDBACK 0.2 0.7 0 0 80 0.5 {{ AMP 0.5 0 0 0 }} }}\n"
        "{{ 3 \"core.many_values\" LINEAR 0.2 0.7 0 0 80 0.5 {{ AMP 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 }} }}\n"
        "{{ 4 \"core.missing_header\" LINEAR {{ AMP 0.5 0 0 0 }} }}\n"
        "{{ 5 \"core.heavy\" {}}}\n"
        "{{ 6 \"core.works\" {}}}\n",
        heavy,
        NEW_SETTINGS
    );
    auto catalog = scan(m_presets, counter_strike);
    EXPECT_EQ(catalog.error(), "");
    EXPECT_EQ(count_listed(catalog), count_listed(before) + 1);
    EXPECT_EQ(catalog.label(KNOWN_PRESETS.size()), "Counter-Strike 2: Works");
    EXPECT_TRUE(Engine::load(m_bin_directory, {catalog.preset_text()}));

    // A damaged file only costs its own game's presets.
    catalog = scan(m_presets, "{ 0 LINEAR 0.2 {");
    EXPECT_EQ(catalog.error(), "");
    EXPECT_EQ(catalog.game_message(), "Counter-Strike 2: Its preset file is damaged.");
    EXPECT_EQ(count_listed(catalog), count_listed(before));

    auto changed                         = m_presets;
    changed[TUNNEL_LARGE_INDEX].settings = heavy;
    catalog                              = scan(changed);
    EXPECT_EQ(catalog.error(), "");
    EXPECT_EQ(count_listed(catalog), count_listed(before) - 1);

    auto found = catalog.find(before[TUNNEL_LARGE].identity);
    EXPECT_EQ(found.slot, 0u);
    EXPECT_EQ(found.message, "Couldn't find a working Tunnel Large in Source.");

    // From a newer version that has one more game.
    found = catalog.find({.game = (PresetGame)PRESET_GAME_COUNT, .name = "New", .fingerprint = 1});
    EXPECT_EQ(found.slot, 0u);
    EXPECT_EQ(found.message, "New needs a newer version of Source DSP.");

    // From a slot that no preset uses.
    found = catalog.find({});
    EXPECT_EQ(found.slot, 0u);
    EXPECT_EQ(found.message, "");
}

TEST_F(CatalogTest, OnlyListsTheGamesOwnPresetsUnderIt)
{
    auto                     catalog = scan(m_presets);
    std::vector<std::string> names{};
    for (std::size_t i{}; i < PRESET_SLOT_COUNT; ++i)
    {
        if (catalog[i].is_listed && catalog[i].identity.game == PresetGame::TeamFortress2)
        {
            names.emplace_back(catalog[i].identity.name);
        }
    }

    EXPECT_EQ(names, (std::vector<std::string>{"Engineer Fly", "Test"}));
    EXPECT_EQ(catalog[TUNNEL_LARGE].identity.game, PresetGame::Source);
    EXPECT_TRUE(catalog[TUNNEL_LARGE].is_listed);

    // The engine doesn't get copies of the game's own.
    EXPECT_FALSE(catalog[KNOWN_PRESETS.size()].is_listed);
}

TEST_F(CatalogTest, KeepsPresetsOfMissingGames)
{
    auto catalog = scan(m_presets);
    auto portal  = std::ranges::find(KNOWN_PRESETS, PresetGame::Portal2, &KnownPreset::game);
    ASSERT_NE(portal, KNOWN_PRESETS.end());

    auto slot  = (std::size_t)(portal - KNOWN_PRESETS.begin());
    auto found = catalog.find(catalog[slot].identity);
    EXPECT_EQ(found.slot, slot);
    EXPECT_EQ(found.message, std::format("{} needs Portal 2.", portal->name));
    EXPECT_EQ(catalog[slot].engine_preset, 0);
    EXPECT_EQ(catalog.label(slot), std::format("Portal 2: {}", portal->name));
    EXPECT_EQ(catalog.game_message(), "");
}

TEST_F(CatalogTest, ListsOnlyPresetsThatCanPlay)
{
    auto check = [](const Catalog &catalog)
    {
        EXPECT_TRUE(catalog[0].is_listed);
        for (std::size_t i = 1; i < PRESET_SLOT_COUNT; ++i)
        {
            EXPECT_TRUE(!catalog[i].is_listed || catalog[i].is_available) << catalog.label(i);
        }
    };

    auto catalog = scan(m_presets);
    check(catalog);
    EXPECT_GT(count_listed(catalog), 1u);

    // Nothing can play without the engine.
    Catalog broken{"No engine."};
    check(broken);
    EXPECT_EQ(count_listed(broken), 0u);
}

// Half-Life: Alyx's own presets need another game, but the rest of its file doesn't.
TEST_F(CatalogTest, KeepsTheFileOfAGameWithAnError)
{
    auto files                                   = to_files(m_presets);
    files[(std::size_t)PresetGame::HalfLifeAlyx] = {.text = std::format("{{ 0 \"core.works\" {}}}\n", NEW_SETTINGS), .error = "It needs more."};

    Catalog catalog{files, m_bin_directory};
    EXPECT_EQ(catalog.error(), "");
    EXPECT_EQ(catalog.game_message(), "Half-Life: Alyx: It needs more.");
    EXPECT_EQ(catalog.label(KNOWN_PRESETS.size()), "Half-Life: Alyx: Works");
}

// Telling people to install a game they already have doesn't help them.
TEST_F(CatalogTest, SaysWhyAnInstalledGameIsBroken)
{
    auto files                                    = to_files(m_presets);
    files[(std::size_t)PresetGame::Portal2].error = "Couldn't open `dsp_presets.txt`.";

    Catalog catalog{files, m_bin_directory};
    auto    portal = std::ranges::find(KNOWN_PRESETS, PresetGame::Portal2, &KnownPreset::game);
    ASSERT_NE(portal, KNOWN_PRESETS.end());

    auto slot  = (std::size_t)(portal - KNOWN_PRESETS.begin());
    auto found = catalog.find(catalog[slot].identity);
    EXPECT_EQ(catalog.error(), "");

    constexpr auto MESSAGE = "Portal 2: Couldn't open `dsp_presets.txt`.";
    EXPECT_EQ(catalog.game_message(), MESSAGE);
    EXPECT_EQ(found.slot, slot);
    EXPECT_EQ(found.message, MESSAGE);

    files[(std::size_t)PresetGame::Source].text = "";
    EXPECT_EQ((Catalog{files, m_bin_directory}.error()), "The Source engine's preset file is damaged.");
}
