#pragma once

#include "engine/engine.hpp"
#include "engine/graph_file.hpp"
#include "engine/library.hpp"
#include "engine/room_process.hpp"
#include "engine/vmix.hpp"
#include "presets.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace source_dsp
{

// Hosts save automation as a value from 0 to 1 over the whole list, so adding a preset can't change its size.
constexpr std::size_t PRESET_SLOT_COUNT = 512;

// What a project saves, so it finds its preset again after a game update.
struct PresetIdentity
{
    PresetGame    game{};
    std::string   name{};
    std::uint64_t fingerprint{};

    bool operator== (const PresetIdentity &) const = default;
};

struct CatalogPreset
{
    PresetIdentity identity{};
    std::int32_t   engine_preset{};

    // Its effects and their values, for the editor.
    EnginePreset effects{};

    // Only for Source 2's graphs, which `mix` plays instead of the engine. It's null for the others.
    std::shared_ptr<VMix> mix{};
    MixGraph              graph{};

    // Whether it's one of Half-Life's rooms, which `RoomChain` plays instead of the engine.
    bool is_room{};

    // Counts up from 1 when a game has different presets with the same name.
    std::int32_t number{};

    // False for free slots, and for presets that don't work or aren't in the installed games.
    bool is_available{};

    // Whether it's in the menu. Copies of another preset and presets that can't play only keep their slot.
    bool is_listed{};
};

struct FoundPreset
{
    std::size_t slot{};

    // Says what's wrong if it isn't the same preset anymore.
    std::string message{};
};

// A game with presets.
struct PresetSource
{
    std::string_view name{};
    std::uint32_t    app_id{};
    std::string_view path{};

    // Whether the game can be installed without this file.
    bool is_optional{};
};

// In the order of `PresetGame`.
std::span<const PresetSource> preset_sources() noexcept;

// A game's preset file. Both are empty when the game isn't installed.
struct GameFile
{
    std::optional<std::string> text{};

    // Why the file of an installed game can't be read.
    std::string error{};
};

// In the order of `PresetGame`.
using GameFiles = std::array<GameFile, PRESET_GAME_COUNT>;

struct GraphFile
{
    // Like `KnownPreset::index`.
    std::int32_t index{};

    std::string name{};
    Graph       graph{};
};

// The effects that a Source 2 game has outside of its preset file. It's empty for other games, and when the game isn't installed.
struct GameGraphs
{
    std::shared_ptr<VMix>  mix{};
    std::vector<GraphFile> files{};

    // Why the graphs of an installed game can't be used.
    std::string error{};
};

// In the order of `PresetGame`.
using GraphFiles = std::array<GameGraphs, PRESET_GAME_COUNT>;

// Half-Life's rooms. It's empty when the game isn't installed.
struct Rooms
{
    std::shared_ptr<RoomLibrary> library{};

    // A running helper, for trying the rooms out.
    std::unique_ptr<RoomProcess> process{};

    // Why the rooms of an installed game can't be used.
    std::string error{};
};

// Every preset in the installed games. The menu leaves out presets that don't work, do nothing or sound exactly like another one. Presets of missing
// games keep their slot, so projects that use them still work once the game is installed.
class Catalog
{
public:
    // Scans the installed games, unless another copy of the plugin already did. This is slow, so never call it on an audio thread.
    static std::shared_ptr<Catalog> shared();

    // Listens to the presets with the engine in `bin_directory`.
    Catalog(const GameFiles &files, const std::filesystem::path &bin_directory, const GraphFiles &graphs = {}, Rooms rooms = {});

    explicit Catalog(std::string error) noexcept;

    // Why no preset can play, or nothing if they can.
    auto &error() const noexcept { return m_error; }

    // Every game's presets in one file for the engine, in the order of `CatalogPreset::engine_preset`. Presets that don't work or repeat an earlier
    // one are replaced with ones that do nothing.
    auto &preset_text() const noexcept { return m_preset_text; }

    // Plays the presets with `CatalogPreset::is_room`, and is null if there are none.
    auto &rooms() const noexcept { return m_rooms; }

    auto &operator[] (std::size_t slot) const noexcept { return m_slots[slot]; }

    // The name in the menu, such as `Hall (2)`.
    std::string title(std::size_t slot) const noexcept;

    // The name with its game in front.
    std::string label(std::size_t slot) const noexcept;

    // Says what's wrong with the installed games. It's empty when nothing is.
    std::string game_message() const noexcept;

    // Sorts games for the menu. The presets that come with the engine are first, then the rest in the order of `PresetGame`.
    static auto menu_order(PresetGame game) noexcept { return std::pair{game != PresetGame::Source, game}; }

    FoundPreset find(const PresetIdentity &identity) const;

    // Returns the slot of a preset that can play. If this game doesn't have it, another one with exactly the same preset is fine.
    std::optional<std::size_t> find_same(PresetGame game, std::uint64_t fingerprint) const noexcept;

private:
    // Keeps the engine's `tier0.dll` loaded. It takes a while to start, and it could start again for every engine and recording reader.
    Library m_dependency{};

    std::string                                m_error{};
    std::string                                m_preset_text{};
    std::shared_ptr<RoomLibrary>               m_rooms{};
    std::array<bool, PRESET_GAME_COUNT>        m_has_game{};
    std::array<std::string, PRESET_GAME_COUNT> m_game_errors{};
    std::vector<CatalogPreset>                 m_slots = std::vector<CatalogPreset>(PRESET_SLOT_COUNT);
};

} // namespace source_dsp
