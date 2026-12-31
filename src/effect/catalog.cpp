#include "catalog.hpp"

#include "block.hpp"
#include "engine/engine.hpp"
#include "engine/graph_file.hpp"
#include "engine/library.hpp"
#include "engine/preset_file.hpp"
#include "engine/recording.hpp"
#include "engine/room_code.hpp"
#include "engine/room_process.hpp"
#include "engine/steam.hpp"
#include "engine/vmix.hpp"
#include "engine/vpk.hpp"
#include "preset_values.hpp"
#include "presets.hpp"
#include "room_chain.hpp"
#include "utility.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace source_dsp
{

namespace
{

constexpr auto *PRESET_PATH = "scripts/dsp_presets.txt";

// A preset that does nothing.
constexpr auto *EMPTY_SETTINGS = "LINEAR 0.2 0.7 0 0 80 0.5 { 0 } ";

// In the order of `PresetGame`. A path that isn't a VPK file is the preset file itself, and Half-Life doesn't have one.
constexpr std::array<PresetSource, PRESET_GAME_COUNT> PRESET_SOURCES{{
    {.name = "Team Fortress 2", .app_id = TEAM_FORTRESS_2_APP_ID, .path = "tf/tf2_misc_dir.vpk"},
    {.name = "Counter-Strike: Source", .app_id = COUNTER_STRIKE_SOURCE_APP_ID, .path = "cstrike/cstrike_pak_dir.vpk"},
    {.name = "Counter-Strike 2", .app_id = COUNTER_STRIKE_2_APP_ID, .path = "game/core/pak01_dir.vpk"},
    {.name = "Momentum Mod", .app_id = MOMENTUM_MOD_PLAYTEST_APP_ID, .path = "momentum/scripts/dsp_presets.txt"},
    {.name = "Half-Life 2", .app_id = HALF_LIFE_2_APP_ID, .path = "episodic/ep1_pak_dir.vpk", .is_optional = true},
    {.name = "Portal 2", .app_id = PORTAL_2_APP_ID, .path = "portal2/scripts/dsp_presets.txt"},
    {.name = "Insurgency", .app_id = INSURGENCY_APP_ID, .path = "insurgency/insurgency_misc_dir.vpk"},
    {.name = "Day of Infamy", .app_id = DAY_OF_INFAMY_APP_ID, .path = "doi/doi_misc_dir.vpk"},
    {.name = "Half-Life", .app_id = HALF_LIFE_APP_ID},
    {.name = "Deadlock", .app_id = DEADLOCK_APP_ID, .path = "game/core/pak01_dir.vpk"},
    {.name = "Half-Life: Alyx", .app_id = HALF_LIFE_ALYX_APP_ID, .path = "game/core/pak01_dir.vpk"},
    {.name = "Source SDK Base 2013 Multiplayer", .app_id = SOURCE_SDK_APP_ID, .path = "hl2/scripts/dsp_presets.txt"},
}};

struct GraphSource
{
    PresetGame       game{};
    std::string_view path{};
};

// The Source 2 games that have effects outside of their preset file.
constexpr auto GRAPH_SOURCES = std::to_array<GraphSource>({
    {.game = PresetGame::CounterStrike2, .path = "csgo/pak01_dir.vpk"},
    {.game = PresetGame::Deadlock, .path = "citadel/pak01_dir.vpk"},
});

struct GraphEffectSource
{
    PresetGame       game{};
    std::int32_t     index{};
    std::string_view name{};
};

// The graphs that work on any sound, and at the end a few effects from inside of a game's main mix. The games' others only place, mix or fade sounds,
// so they do nothing here. The numbers can't change.
constexpr auto GRAPH_EFFECTS = std::to_array<GraphEffectSource>({
    {PresetGame::CounterStrike2, FIRST_GRAPH_INDEX, "core_grenade_shock_ring1"},
    {PresetGame::CounterStrike2, FIRST_GRAPH_INDEX + 1, "core_grenade_shock_ring2"},
    {PresetGame::CounterStrike2, FIRST_GRAPH_INDEX + 2, "core_grenade_shock_ring3"},
    {PresetGame::CounterStrike2, FIRST_GRAPH_INDEX + 3, "csgo_voip"},
    {PresetGame::CounterStrike2, FIRST_GRAPH_INDEX + 4, "headphone_eq_default"},
    {PresetGame::CounterStrike2, FIRST_GRAPH_INDEX + 5, "headphone_eq_gamer"},
    {PresetGame::CounterStrike2, FIRST_GRAPH_INDEX + 6, "headphone_eq_studio"},
    {PresetGame::Deadlock, FIRST_GRAPH_INDEX, "fx_radio_voice"},
    {PresetGame::Deadlock, FIRST_GRAPH_INDEX + 1, "fx_kelvin_sphere"},
    {PresetGame::Deadlock, FIRST_GRAPH_INDEX + 2, "fx_chrono_sphere"},
    {PresetGame::Deadlock, FIRST_GRAPH_INDEX + 3, "fx_singularity"},
    {PresetGame::Deadlock, FIRST_GRAPH_INDEX + 4, "fx_viscous_goo"},
    {PresetGame::Deadlock, FIRST_GRAPH_INDEX + 5, "fx_player_silenced"},
    {PresetGame::Deadlock, FIRST_GRAPH_INDEX + 6, "fx_ability_affected_vo"},
    {PresetGame::Deadlock, FIRST_GRAPH_INDEX + 7, "citadel_hero_ult_vo"},
    {PresetGame::Deadlock, FIRST_GRAPH_INDEX + 8, "citadel_hero_death_vo"},
    {PresetGame::Deadlock, FIRST_GRAPH_INDEX + 9, "citadel_voip"},
    {PresetGame::Deadlock, FIRST_GRAPH_INDEX + 10, "music_urn"},
    {PresetGame::Deadlock, FIRST_GRAPH_INDEX + 11, "rvb_interior_small"},
    {PresetGame::Deadlock, FIRST_GRAPH_INDEX + 12, "rvb_interior_medium"},
    {PresetGame::Deadlock, FIRST_GRAPH_INDEX + 13, "rvb_interior_large"},
    {PresetGame::Deadlock, FIRST_GRAPH_INDEX + 14, "ir_default"},
    {PresetGame::Deadlock, FIRST_GRAPH_INDEX + 15, "ir_int_small"},
    {PresetGame::Deadlock, FIRST_GRAPH_INDEX + 16, "ir_int_med"},
    {PresetGame::Deadlock, FIRST_GRAPH_INDEX + 17, "ir_int_large"},
    {PresetGame::Deadlock, FIRST_GRAPH_INDEX + 18, "audio.Flanger1"},
    {PresetGame::Deadlock, FIRST_GRAPH_INDEX + 19, "lf_compressor_main"},
    {PresetGame::Deadlock, FIRST_GRAPH_INDEX + 20, "audio.Dynamics3Band5"},
});

// One preset of a game, from its preset file, its graphs or Half-Life's rooms.
struct Entry
{
    PresetGame            game{};
    std::int32_t          index{};
    FilePreset            preset{};
    std::uint64_t         fingerprint{};
    bool                  works{};
    std::shared_ptr<VMix> mix{};
    MixGraph              graph{};
    bool                  is_room{};
    EnginePreset          room{};

    // Games repeat a lot of presets, and the engine only gets the first of each. It's 0 for everything that doesn't play in the engine.
    std::int32_t engine_preset{};
};

GameFile read_game_file(const PresetSource &source)
{
    if (source.path.empty())
    {
        return {};
    }

    auto folder = find_steam_app(source.app_id);
    if (!folder)
    {
        return folder.error().is_missing ? GameFile{} : GameFile{.error = std::move(folder.error().message)};
    }

    auto            path = folder.value() / source.path;
    std::error_code error{};
    if (source.is_optional && !std::filesystem::exists(path, error) && !error)
    {
        return {};
    }

    auto text = path.extension() == ".vpk" ? Vpk::open(path).and_then([](auto &&vpk) { return vpk.read(PRESET_PATH); }) : read_file(path);

    return text ? GameFile{.text = std::move(text.value())} : GameFile{.error = std::move(text.error())};
}

// Returns the graph's number and name, or nothing if it isn't an effect that works on its own.
std::optional<std::pair<std::int32_t, std::string_view>> identify_graph(PresetGame game, std::string_view name)
{
    constexpr std::string_view REVERB_PREFIX = "reverb_";
    if (name.starts_with(REVERB_PREFIX))
    {
        // Their names are like `reverb_10_warehouse`.
        std::int32_t number{};
        auto         rest = name.substr(REVERB_PREFIX.size());
        auto [end, error] = std::from_chars(rest.data(), rest.data() + rest.size(), number);
        if (error == std::errc{})
        {
            return {{FIRST_REVERB_INDEX + number, rest.substr((std::size_t)(end - rest.data()))}};
        }
    }

    auto effect = std::ranges::find_if(GRAPH_EFFECTS, [&](auto &&candidate) { return candidate.game == game && candidate.name == name; });
    if (effect == GRAPH_EFFECTS.end())
    {
        return {};
    }

    return {{effect->index, name}};
}

// Both games play these at full volume next to the sound that they're for.
bool is_reverb(std::int32_t index, std::string_view name) noexcept
{
    return (index >= FIRST_REVERB_INDEX && index < FIRST_GRAPH_INDEX) || name.starts_with("rvb_") || name.starts_with("ir_");
}

// Reads the recordings of a graph's convolution reverbs from the same file. Everything else doesn't need `reader`, so it can be an error.
std::expected<void, std::string> load_recordings(Graph &graph, const Vpk &vpk, const std::expected<RecordingReader, std::string> &reader)
{
    for (auto &&effect : graph.effects)
    {
        if (effect.recording_path.empty())
        {
            continue;
        }

        if (!reader)
        {
            return std::unexpected{reader.error()};
        }

        // The game's own copy has this added to its name.
        auto recording = vpk.read(effect.recording_path + "_c").and_then([&](auto &&contents) { return reader->read(contents); });
        if (!recording)
        {
            return std::unexpected{std::move(recording.error())};
        }

        effect.recording = std::make_shared<Recording>(std::move(recording.value()));
    }

    return {};
}

// Leaves its reader in `reader`, which can read the files of other games too.
GameGraphs read_graphs(const GraphSource &source, std::optional<GraphReader> &reader)
{
    auto folder = find_steam_app(PRESET_SOURCES[(std::size_t)source.game].app_id);
    if (!folder)
    {
        // The preset file already has the same error.
        return {};
    }

    constexpr std::string_view PREFIX = "sounds/graphs/";
    constexpr std::string_view SUFFIX = ".vmix_c";
    auto                       game   = folder.value() / "game";
    auto                       vpk    = Vpk::open(game / source.path);
    if (!vpk)
    {
        return {.error = std::move(vpk.error())};
    }

    auto files = vpk->read_all(PREFIX, SUFFIX);
    if (!files)
    {
        return {.error = std::move(files.error())};
    }

    auto bin_directory = game / "bin" / "win64";
    auto loaded        = GraphReader::load(bin_directory);
    if (!loaded)
    {
        return {.error = std::move(loaded.error())};
    }

    reader = std::move(loaded.value());

    auto mix = VMix::load(bin_directory);
    if (!mix)
    {
        return {.error = std::move(mix.error())};
    }

    GameGraphs graphs{.mix = std::move(mix.value())};
    for (auto &&[path, contents] : files.value())
    {
        auto name = std::string_view{path}.substr(PREFIX.size(), path.size() - PREFIX.size() - SUFFIX.size());
        if (name == "__main__")
        {
            auto recordings = find_engine_directory().transform_error(
                                                         [](auto &&error) { return std::move(error.message); }
            ).and_then([](auto &&directory) { return RecordingReader::load(directory); });
            for (auto &&[effect_name, graph] : reader->read_effects(contents).value_or({}))
            {
                auto identity = identify_graph(source.game, effect_name);
                if (!identity)
                {
                    continue;
                }

                auto loaded_recordings = load_recordings(graph, vpk.value(), recordings);
                if (loaded_recordings)
                {
                    graphs.files.emplace_back(GraphFile{.index = identity->first, .name = effect_name, .graph = std::move(graph)});
                }
                else
                {
                    graphs.error = std::move(loaded_recordings.error());
                }
            }

            continue;
        }

        auto identity = identify_graph(source.game, name);
        if (!identity)
        {
            continue;
        }

        // Some only work together with other sounds in the game, so it's fine if one can't be read.
        auto graph = reader->read(contents);
        if (graph)
        {
            graphs.files.emplace_back(GraphFile{.index = identity->first, .name = std::string{identity->second}, .graph = std::move(graph.value())});
        }
    }

    return graphs;
}

// Half-Life: Alyx has a few presets that aren't in its preset file. Its own code can't read them outside of the game, so `reader` is another game's.
void add_alyx_presets(GameFile &file, std::optional<GraphReader> &reader)
{
    auto folder = find_steam_app(HALF_LIFE_ALYX_APP_ID);
    if (!folder || !file.text)
    {
        return;
    }

    if (!reader)
    {
        file.error = "Install Counter-Strike 2 or Deadlock to use its presets.";

        return;
    }

    auto presets = Vpk::open(folder.value() / "game" / "hlvr" / "pak01_dir.vpk")
                       .and_then([](auto &&vpk) { return vpk.read("soundstacks/mixgraph.vmix_c"); })
                       .and_then([&](auto &&contents) { return reader->read_presets(contents); });
    if (presets)
    {
        file.text.value() += presets.value();
    }
    else
    {
        file.error = std::move(presets.error());
    }
}

auto read_rooms()
{
    auto folder = find_steam_app(HALF_LIFE_APP_ID);
    if (!folder)
    {
        return folder.error().is_missing ? Rooms{} : Rooms{.error = std::move(folder.error().message)};
    }

    auto library = RoomLibrary::load(folder.value());
    if (!library)
    {
        return Rooms{.error = std::move(library.error())};
    }

    auto process = library.value()->start();

    return process ? Rooms{.library = std::move(library.value()), .process = std::move(process.value())} : Rooms{.error = std::move(process.error())};
}

// Loud, then quiet, then silent, so gates and tails count too.
auto make_test_sound(std::size_t frame_count)
{
    Random                    random{};
    std::vector<StereoSample> sound(frame_count);
    for (std::size_t i{}; i < frame_count * 3 / 4; ++i)
    {
        constexpr std::int32_t LOUD  = 29000;
        constexpr std::int32_t QUIET = 1000;
        sound[i]                     = make_noise_frame(random, i < frame_count / 2 ? LOUD : QUIET);
    }

    return sound;
}

auto hash_sound(std::span<StereoSample> sound) noexcept
{
    return std::hash<std::string_view>{}({(char *)sound.data(), sound.size_bytes()});
}

auto to_text(std::span<Entry> entries) noexcept
{
    std::string text{};
    for (std::size_t i{}; i < entries.size(); ++i)
    {
        bool is_used  = entries[i].works && entries[i].engine_preset == (std::int32_t)i;
        text         += std::format("{{ {} {}}}\n", i, is_used ? entries[i].preset.settings : EMPTY_SETTINGS);
    }

    return text;
}

// Tries presets in its own copy of the engine, so one that crashes it never gets to play.
class PresetTester
{
public:
    PresetTester(
        const std::filesystem::path &bin_directory, RoomLibrary *rooms, std::unique_ptr<RoomProcess> room_process, std::span<Entry> entries
    ) noexcept : m_bin_directory{bin_directory}, m_rooms{rooms}, m_room_process{std::move(room_process)}, m_entries{entries}
    {}

    auto &error() const noexcept { return m_error; }

    // Returns a hash of what comes out, or nothing if the preset doesn't work.
    std::optional<std::size_t> listen(std::size_t entry, std::vector<StereoSample> sound)
    {
        auto &graph = m_entries[entry].graph;
        if (m_entries[entry].mix != nullptr)
        {
            m_entries[entry].works = m_entries[entry].mix->try_graph(graph, graph.effects.values, sound);
            if (!m_entries[entry].works)
            {
                return {};
            }

            return hash_sound(sound);
        }

        if (m_entries[entry].is_room)
        {
            m_entries[entry].works = m_room_process != nullptr && try_room(*m_room_process, to_room_values(m_entries[entry].room), sound);
            if (m_entries[entry].works)
            {
                return hash_sound(sound);
            }

            // The next one needs a new helper.
            m_room_process = m_rooms->start().value_or(nullptr);

            return {};
        }

        if (!load())
        {
            return {};
        }

        m_engine->restart_random();

        if (m_engine->try_preset(m_entries[entry].engine_preset, sound))
        {
            return hash_sound(sound);
        }

        // The next one needs a new engine, without this preset and its copies.
        m_engine = nullptr;

        for (auto &&other : m_entries)
        {
            other.works = other.works && other.fingerprint != m_entries[entry].fingerprint;
        }

        return {};
    }

    // Returns the preset's effects, or none if the engine can't load anymore.
    auto read(std::size_t entry)
    {
        if (m_entries[entry].mix != nullptr)
        {
            return m_entries[entry].graph.effects;
        }

        if (m_entries[entry].is_room)
        {
            return m_entries[entry].room;
        }

        return load() ? m_engine->read_preset(m_entries[entry].engine_preset) : EnginePreset{};
    }

private:
    bool load()
    {
        if (m_engine == nullptr && m_error.empty())
        {
            auto engine = Engine::load(m_bin_directory, {to_text(m_entries)});
            if (engine)
            {
                m_engine = std::move(engine.value());
            }
            else
            {
                m_error = std::move(engine.error());
            }
        }

        return m_engine != nullptr;
    }

    const std::filesystem::path &m_bin_directory;
    RoomLibrary                 *m_rooms{};
    std::unique_ptr<RoomProcess> m_room_process{};
    std::span<Entry>             m_entries{};
    std::unique_ptr<Engine>      m_engine{};
    std::string                  m_error{};
};

// Finds the presets that do something and don't sound exactly like one before them in `order`.
auto find_unique(PresetTester &tester, std::span<Entry> entries, std::span<std::size_t> order)
{
    // Some presets only differ after a long delay, but most don't need the slow test.
    constexpr std::size_t SHORT_FRAMES = 11025;
    constexpr std::size_t LONG_FRAMES  = 44100;

    std::set<std::uint64_t>                         fingerprints{};
    std::map<std::size_t, std::vector<std::size_t>> groups{};
    auto                                            sound   = make_test_sound(SHORT_FRAMES);
    auto                                            nothing = hash_sound(sound);
    for (auto &&i : order)
    {
        if (!entries[i].works || !fingerprints.insert(entries[i].fingerprint).second)
        {
            continue;
        }

        auto hash = tester.listen(i, sound);
        if (hash)
        {
            groups[hash.value()].emplace_back(i);
        }
    }

    std::set<std::size_t> unique{};
    sound = make_test_sound(LONG_FRAMES);
    for (auto &&[hash, group] : groups)
    {
        if (group.size() == 1 && hash != nothing)
        {
            unique.insert(group.front());

            continue;
        }

        // Starts with the sound itself, so a preset that changes nothing isn't unique.
        std::set hashes{hash_sound(sound)};
        for (auto &&i : group)
        {
            auto long_hash = tester.listen(i, sound);
            if (long_hash && hashes.insert(long_hash.value()).second)
            {
                unique.insert(i);
            }
        }
    }

    return unique;
}

// Turns a Source 2 name like `core.player.death_muffle` into `Player Death Muffle`.
auto clean_name(std::string_view name) noexcept
{
    constexpr std::string_view PREFIX = "core.";
    if (name.starts_with(PREFIX))
    {
        name.remove_prefix(PREFIX.size());
    }

    // What's left of a name after its number starts with one of these.
    name.remove_prefix(std::min(name.find_first_not_of("._-"), name.size()));

    std::string cleaned{};
    for (auto &&character : name)
    {
        bool is_separator  = character == '.' || character == '_' || character == '-';
        bool is_first      = cleaned.empty() || cleaned.back() == ' ';
        bool is_lowercase  = character >= 'a' && character <= 'z';
        cleaned           += is_separator ? ' ' : is_first && is_lowercase ? (char)(character - 'a' + 'A') : character;
    }

    return cleaned;
}

auto choose_name(const Entry &entry)
{
    if (!entry.preset.name.empty())
    {
        return clean_name(entry.preset.name);
    }

    // Some games share presets, and the one that's known may not be installed.
    auto known = std::ranges::find(KNOWN_PRESETS, entry.fingerprint, &KnownPreset::fingerprint);
    if (known != KNOWN_PRESETS.end())
    {
        return std::string{known->name};
    }

    // The games number their presets the same way, so a new version of a known preset gets the same name.
    for (auto &&game : {PresetGame::Source, PresetGame::CounterStrikeSource})
    {
        known = std::ranges::find_if(KNOWN_PRESETS, [&](auto &&preset) { return preset.game == game && preset.index == entry.index; });
        if (known != KNOWN_PRESETS.end())
        {
            return std::string{known->name};
        }
    }

    return std::format("Preset {}", entry.index);
}

// Collects the effects that can be added to each engine's presets. Their values come from the first preset that has them.
void find_additions(std::span<CatalogPreset> presets)
{
    // The first two make their own sound instead of changing the one they get, and the last one needs a recording.
    constexpr std::array NOT_ADDABLE{ProcessorType::Oscillator, ProcessorType::MixOscillator, ProcessorType::MixConvolution};

    auto name = [](auto &&addition) noexcept { return effect_name(addition.type); };

    // Source 2's games each have their own engine.
    std::map<std::pair<VMix *, bool>, std::shared_ptr<std::vector<AddableEffect>>> engines{};
    for (auto &&preset : presets)
    {
        if (!preset.is_available)
        {
            continue;
        }

        auto &additions = engines[{preset.mix.get(), preset.is_room}];
        if (additions == nullptr)
        {
            additions = std::make_shared<std::vector<AddableEffect>>();
        }

        auto &effects = preset.effects;
        for (std::size_t i{}; i < effects.types.size(); ++i)
        {
            auto type     = effects.types[i];
            bool is_known = std::ranges::contains(*additions, effect_name(type), name);
            if (type == ProcessorType::None || is_known || std::ranges::contains(NOT_ADDABLE, type))
            {
                continue;
            }

            auto &addition = additions->emplace_back(AddableEffect{.type = type, .values = effects.values.processors[i]});
            if (preset.mix != nullptr)
            {
                addition.settings = preset.graph.settings[i];
                addition.mix      = preset.graph.mixes[i];
            }
        }

        effects.additions              = additions;
        preset.graph.effects.additions = additions;
    }

    for (auto &&additions : engines | std::views::values)
    {
        std::ranges::sort(*additions, {}, name);
    }
}

} // namespace

std::span<const PresetSource> preset_sources() noexcept
{
    return PRESET_SOURCES;
}

std::shared_ptr<Catalog> Catalog::shared()
{
    static std::mutex             mutex{};
    static std::weak_ptr<Catalog> current{};

    std::scoped_lock lock{mutex};
    auto             catalog = current.lock();
    if (catalog != nullptr)
    {
        return catalog;
    }

    auto directory = find_engine_directory();
    if (!directory)
    {
        auto &error = directory.error();
        catalog     = std::make_shared<Catalog>(
            error.is_missing ? std::format("Source DSP needs Source SDK Base 2013 Multiplayer, which is free on Steam. {}", error.message)
                             : std::move(error.message)
        );
    }
    else
    {
        // This mostly waits for the helper program and needs nothing from the other games, so it runs at the same time.
        auto rooms = std::async(std::launch::async, read_rooms);

        auto      dependency = Library::hold(directory.value() / "tier0.dll");
        GameFiles files{};
        std::ranges::transform(PRESET_SOURCES, files.begin(), read_game_file);

        // Team Fortress 2's file has the SDK's presets too, and it goes first like its engine does.
        auto &source        = files[(std::size_t)PresetGame::Source];
        auto &team_fortress = files[(std::size_t)PresetGame::TeamFortress2];
        if (team_fortress.text || (!source.text && source.error.empty()))
        {
            source = team_fortress;
        }

        if (source.error.empty())
        {
            GraphFiles                 graphs{};
            std::optional<GraphReader> reader{};
            for (auto &&graph_source : GRAPH_SOURCES)
            {
                graphs[(std::size_t)graph_source.game] = read_graphs(graph_source, reader);
            }

            add_alyx_presets(files[(std::size_t)PresetGame::HalfLifeAlyx], reader);
            catalog               = std::make_shared<Catalog>(files, directory.value(), graphs, rooms.get());
            catalog->m_dependency = std::move(dependency);
        }
        else
        {
            catalog = std::make_shared<Catalog>(std::move(source.error));
        }
    }

    current = catalog;

    return catalog;
}

Catalog::Catalog(std::string error) noexcept : m_error{std::move(error)}
{
    for (std::size_t i{}; i < KNOWN_PRESETS.size(); ++i)
    {
        auto &known = KNOWN_PRESETS[i];
        m_slots[i]  = {.identity = {.game = known.game, .name = std::string{known.name}, .fingerprint = known.fingerprint}};
    }

    // Slot 0 is `None`, which is always in the menu.
    m_slots[0].is_listed = true;
}

Catalog::Catalog(const GameFiles &files, const std::filesystem::path &bin_directory, const GraphFiles &graphs, Rooms rooms) : Catalog{std::string{}}
{
    std::vector<Entry>                    entries{};
    std::map<std::uint64_t, std::int32_t> engine_presets{};

    auto add_file = [&](PresetGame game)
    {
        auto  i       = (std::size_t)game;
        auto &file    = files[i];
        auto  presets = file.text.and_then(parse_presets);
        if (!presets)
        {
            if (file.text || !file.error.empty())
            {
                m_game_errors[i] = std::format("{}: {}", PRESET_SOURCES[i].name, file.text ? "Its preset file is damaged." : file.error);
            }

            return;
        }

        m_has_game[i] = true;

        if (!file.error.empty())
        {
            m_game_errors[i] = std::format("{}: {}", PRESET_SOURCES[i].name, file.error);
        }

        for (std::size_t j{}; j < presets->size(); ++j)
        {
            auto &preset      = presets.value()[j];
            auto  fingerprint = source_dsp::fingerprint(preset);
            bool  works       = is_supported(preset);
            auto  number      = works ? engine_presets.try_emplace(fingerprint, (std::int32_t)entries.size()).first->second : 0;
            entries.emplace_back(
                Entry{
                    .game          = game,
                    .index         = (std::int32_t)j,
                    .preset        = std::move(preset),
                    .fingerprint   = fingerprint,
                    .works         = works,
                    .engine_preset = number
                }
            );
        }
    };

    // These have to be first, because everything that doesn't play in the engine uses their empty preset 0.
    add_file(PresetGame::Source);
    for (std::size_t i{}; i < PRESET_GAME_COUNT; ++i)
    {
        if ((PresetGame)i != PresetGame::Source)
        {
            add_file((PresetGame)i);
        }
    }

    if (!m_has_game[(std::size_t)PresetGame::Source])
    {
        m_error = "The Source engine's preset file is damaged.";

        return;
    }

    for (std::size_t i{}; i < PRESET_GAME_COUNT; ++i)
    {
        auto &source = graphs[i];
        for (auto &&[index, name, graph] : source.files)
        {
            auto prepared = source.mix->prepare(graph);
            if (!prepared)
            {
                continue;
            }

            prepared->adds_input = is_reverb(index, name);

            FilePreset preset{.name = name, .settings = graph.text()};
            auto       fingerprint = source_dsp::fingerprint(preset);
            preset.settings        = EMPTY_SETTINGS;
            entries.emplace_back(
                Entry{
                    .game        = (PresetGame)i,
                    .index       = index,
                    .preset      = std::move(preset),
                    .fingerprint = fingerprint,
                    .works       = true,
                    .mix         = source.mix,
                    .graph       = std::move(prepared.value())
                }
            );
        }

        if (m_game_errors[i].empty() && !source.error.empty())
        {
            m_game_errors[i] = std::format("{}: {}", PRESET_SOURCES[i].name, source.error);
        }
    }

    if (!rooms.error.empty())
    {
        m_game_errors[(std::size_t)PresetGame::HalfLife] = std::format("Half-Life: {}", rooms.error);
    }

    if (rooms.process != nullptr)
    {
        m_rooms                                       = std::move(rooms.library);
        m_has_game[(std::size_t)PresetGame::HalfLife] = true;

        // Room 0 is off.
        for (std::size_t i = 1; i < ROOM_COUNT; ++i)
        {
            auto       &values   = m_rooms->rooms()[i];
            std::string settings = "ROOM";
            for (auto &&value : values)
            {
                settings += std::format(" {}", value);
            }

            auto fingerprint = source_dsp::fingerprint({.settings = std::move(settings)});
            entries.emplace_back(
                Entry{
                    .game        = PresetGame::HalfLife,
                    .index       = (std::int32_t)i,
                    .preset      = {.settings = EMPTY_SETTINGS},
                    .fingerprint = fingerprint,
                    .works       = true,
                    .is_room     = true,
                    .room        = to_effects(values)
                }
            );
        }
    }

    constexpr auto                                NOT_FOUND = (std::size_t)-1;
    std::vector                                   slots(entries.size(), NOT_FOUND);
    std::array<std::size_t, KNOWN_PRESETS.size()> found{};
    found.fill(NOT_FOUND);

    auto assign = [&](std::size_t slot, std::size_t entry) noexcept
    {
        found[slot]  = entry;
        slots[entry] = slot;
    };

    // Look for the settings first, since an update can move presets around.
    for (std::size_t i = 1; i < KNOWN_PRESETS.size(); ++i)
    {
        auto entry = std::ranges::find_if(
            entries, [&](auto &&value) { return value.game == KNOWN_PRESETS[i].game && value.fingerprint == KNOWN_PRESETS[i].fingerprint; }
        );
        if (entry != entries.end())
        {
            assign(i, (std::size_t)(entry - entries.begin()));
        }
    }

    // A preset that's still in its old place has new settings.
    for (std::size_t i = 1; i < KNOWN_PRESETS.size(); ++i)
    {
        auto entry =
            std::ranges::find_if(entries, [&](auto &&value) { return value.game == KNOWN_PRESETS[i].game && value.index == KNOWN_PRESETS[i].index; });
        if (found[i] == NOT_FOUND && entry != entries.end() && slots[(std::size_t)(entry - entries.begin())] == NOT_FOUND)
        {
            assign(i, (std::size_t)(entry - entries.begin()));
        }
    }

    // Known presets go first, so a new copy never takes over from one. The engine's own go before the copies in other games.
    std::vector<std::size_t> order(entries.size());
    std::iota(order.begin(), order.end(), 0);
    std::ranges::stable_sort(order, {}, [&](std::size_t entry) { return std::pair{slots[entry] == NOT_FOUND, menu_order(entries[entry].game)}; });

    PresetTester tester{bin_directory, m_rooms.get(), std::move(rooms.process), entries};
    auto         unique = find_unique(tester, entries, order);
    if (!tester.error().empty())
    {
        m_error = tester.error();

        return;
    }

    m_preset_text = to_text(entries);

    auto fill = [&](CatalogPreset &preset, std::size_t entry)
    {
        preset.identity.fingerprint = entries[entry].fingerprint;
        preset.engine_preset        = entries[entry].engine_preset;
        preset.effects              = tester.read(entry);
        preset.mix                  = entries[entry].mix;
        preset.graph                = entries[entry].graph;
        preset.is_room              = entries[entry].is_room;
        preset.is_available         = true;
        preset.is_listed            = unique.contains(entry);
    };

    m_slots[0].is_available = true;

    for (std::size_t i = 1; i < KNOWN_PRESETS.size(); ++i)
    {
        if (found[i] != NOT_FOUND && entries[found[i]].works)
        {
            fill(m_slots[i], found[i]);
        }
    }

    auto free_slot = KNOWN_PRESETS.size();
    for (auto &&i : order)
    {
        if (slots[i] == NOT_FOUND && unique.contains(i) && free_slot < PRESET_SLOT_COUNT)
        {
            m_slots[free_slot].identity = {.game = entries[i].game, .name = choose_name(entries[i])};
            fill(m_slots[free_slot], i);
            ++free_slot;
        }
    }

    find_additions(m_slots);

    std::map<std::tuple<PresetGame, std::string>, std::vector<CatalogPreset *>> names{};
    for (auto &&preset : m_slots)
    {
        if (preset.is_listed)
        {
            names[{preset.identity.game, preset.identity.name}].emplace_back(&preset);
        }
    }

    for (auto &&presets : std::views::values(names))
    {
        for (std::size_t i{}; i < presets.size() && presets.size() > 1; ++i)
        {
            presets[i]->number = (std::int32_t)i + 1;
        }
    }
}

std::string Catalog::title(std::size_t slot) const noexcept
{
    auto &preset = m_slots[slot];

    return preset.number == 0 ? preset.identity.name : std::format("{} ({})", preset.identity.name, preset.number);
}

std::string Catalog::label(std::size_t slot) const noexcept
{
    auto &identity = m_slots[slot].identity;
    if (slot == 0 || identity.name.empty())
    {
        return title(slot);
    }

    return std::format("{}: {}", PRESET_GAME_LABELS[(std::size_t)identity.game], title(slot));
}

std::string Catalog::game_message() const noexcept
{
    std::string message{};
    for (auto &&error : m_game_errors)
    {
        if (!error.empty())
        {
            message += message.empty() ? "" : " ";
            message += error;
        }
    }

    return message;
}

FoundPreset Catalog::find(const PresetIdentity &identity) const
{
    // A host can select a slot that no preset uses, and save that.
    if (identity.name.empty())
    {
        return {};
    }

    auto search = [&](auto &&matches)
    {
        auto preset = std::ranges::find_if(m_slots, matches);

        return preset == m_slots.end() ? std::optional<std::size_t>{} : (std::size_t)(preset - m_slots.begin());
    };

    auto same = find_same(identity.game, identity.fingerprint);
    if (same)
    {
        return {.slot = same.value(), .message = {}};
    }

    auto game = (std::size_t)identity.game;
    if (game >= PRESET_GAME_COUNT)
    {
        return {.slot = 0, .message = std::format("{} needs a newer version of Source DSP.", identity.name)};
    }

    if (!m_has_game[game])
    {
        // Keep the slot of a known preset, so it's still the selected one once the game is there.
        auto slot    = search([&](auto &&preset) { return preset.identity == identity; });
        auto message = !m_error.empty()             ? ""
                     : !m_game_errors[game].empty() ? m_game_errors[game]
                                                    : std::format("{} needs {}.", identity.name, PRESET_SOURCES[game].name);

        return {.slot = slot.value_or(0), .message = std::move(message)};
    }

    auto changed =
        search([&](auto &&preset) { return preset.is_available && preset.identity.game == identity.game && preset.identity.name == identity.name; });
    if (changed)
    {
        return {.slot = changed.value(), .message = std::format("A game update changed how {} sounds.", identity.name)};
    }

    return {.slot = 0, .message = std::format("Couldn't find a working {} in {}.", identity.name, PRESET_GAME_LABELS[game])};
}

std::optional<std::size_t> Catalog::find_same(PresetGame game, std::uint64_t fingerprint) const noexcept
{
    std::optional<std::size_t> same{};
    for (std::size_t i{}; i < m_slots.size(); ++i)
    {
        auto &preset = m_slots[i];
        if (!preset.is_available || preset.identity.fingerprint != fingerprint)
        {
            continue;
        }

        if (preset.identity.game == game)
        {
            return i;
        }

        same = same.value_or(i);
    }

    return same;
}

} // namespace source_dsp
