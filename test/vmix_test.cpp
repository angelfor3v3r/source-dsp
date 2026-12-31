// These run Source 2's own code, so most of them skip without Counter-Strike 2.

#include "effect/block.hpp"
#include "effect/catalog.hpp"
#include "effect/chain_builder.hpp"
#include "effect/effect.hpp"
#include "effect/preset_values.hpp"
#include "effect/presets.hpp"
#include "engine/engine.hpp"
#include "engine/graph_file.hpp"
#include "engine/library.hpp"
#include "engine/recording.hpp"
#include "engine/steam.hpp"
#include "engine/vmix.hpp"
#include "engine/vpk.hpp"
#include "helpers.hpp"
#include "utility.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <memory>
#include <numeric>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>
#include <Windows.h>

using namespace source_dsp;
using namespace std::string_literals;

namespace
{

class VMixTest : public GamePresetTest
{
protected:
    void SetUp() override
    {
        find_slots(COUNTER_STRIKE_2_APP_ID, "Counter-Strike 2", [](auto &&preset) { return preset.mix != nullptr; });
    }
};

class DeadlockTest : public GamePresetTest
{
protected:
    // Deadlock's interiors are the only ones that are made for one channel.
    void SetUp() override
    {
        find_slots(DEADLOCK_APP_ID, "Deadlock", [](auto &&preset) { return preset.mix != nullptr && preset.graph.channel_count == 1; });
    }
};

auto level_of(std::span<StereoSample> sound) noexcept
{
    double sum{};
    for (auto &&sample : sound)
    {
        sum += (double)sample.left * sample.left + (double)sample.right * sample.right;
    }

    return std::sqrt(sum / (double)(2 * sound.size()));
}

// Plays a sound through a preset with these values, without anything else around it.
auto play_graph(const CatalogPreset &preset, const MixGraph &graph, const PresetValues &values, std::vector<StereoSample> sound)
{
    auto chain = preset.mix->create(graph, values, DEFAULT_SEED);
    for (std::size_t i{}; i < sound.size(); i += BLOCK_FRAMES)
    {
        chain->process(std::span{sound}.subspan(i).first<BLOCK_FRAMES>());
    }

    return sound;
}

// A changed preset only replays as much old sound as can still be heard. This compares its tail with one that replayed 10 seconds, and returns how
// many it compared.
auto count_full_tails(const Catalog &catalog, std::span<const std::size_t> slots)
{
    constexpr std::size_t SOUND_BLOCKS = 861;
    auto                  sound        = make_noise(BLOCK_FRAMES * SOUND_BLOCKS * 2);
    std::size_t           count{};
    for (auto &&slot : slots)
    {
        SCOPED_TRACE(catalog.label(slot));

        auto       &preset = catalog[slot];
        std::vector changes{preset.effects};
        for (auto &&types : {std::vector{ProcessorType::MixDelay, ProcessorType::MixDelay}, std::vector{ProcessorType::MixModulatedDelay}})
        {
            auto changed = preset.effects;
            for (auto &&type : types)
            {
                changed.add(type);
            }

            changes.emplace_back(changed);
        }

        for (auto &&changed : changes)
        {
            // Without the dry sound, two long delays are silent for two seconds before their first echo. How far a wobble has moved depends on how
            // much got replayed, so that has to go.
            for (std::size_t i{}; i < changed.types.size(); ++i)
            {
                auto &values = changed.values.processors[i];
                for (auto &&knob : find_knobs(changed.types[i], values))
                {
                    bool is_added = changed.values.added[i] != ProcessorType::None;
                    if (knob.name.starts_with("Wobble") || (is_added && knob.name == "Dry"))
                    {
                        values[knob.value] = knob.minimum;
                    }
                    else if (is_added && knob.name == "Time")
                    {
                        values[knob.value] = knob.maximum;
                    }
                }
            }

            auto chain  = preset.mix->create(preset.graph, changed.values, DEFAULT_SEED);
            auto blocks = find_replay_blocks(*chain, changed);
            if (blocks == ChainBuilder::REPLAY_BLOCKS)
            {
                continue;
            }

            auto                  start    = (SOUND_BLOCKS - blocks) * BLOCK_FRAMES;
            auto                  expected = play_graph(preset, preset.graph, changed.values, sound);
            auto                  tail     = play_graph(preset, preset.graph, changed.values, {sound.begin() + (std::ptrdiff_t)start, sound.end()});
            constexpr std::size_t PART_FRAMES = BLOCK_FRAMES * 43;
            for (auto i = SOUND_BLOCKS * BLOCK_FRAMES; i + PART_FRAMES <= sound.size(); i += PART_FRAMES)
            {
                auto expected_level = level_of(std::span{expected}.subspan(i, PART_FRAMES));
                auto level          = level_of(std::span{tail}.subspan(i - start, PART_FRAMES));

                // Below this, rounding makes too much of a difference.
                constexpr auto QUIET = 10.0;
                if (expected_level > QUIET || level > QUIET)
                {
                    EXPECT_GT(level, expected_level * 0.8);
                    EXPECT_LT(level, expected_level * 1.25);
                }
            }

            ++count;
        }
    }

    return count;
}

} // namespace

TEST_F(VMixTest, PlaysEveryReverbLikeTheGame)
{
    auto sound = make_noise(BLOCK_FRAMES * 60);
    for (auto &&slot : m_slots)
    {
        SCOPED_TRACE(m_catalog->label(slot));

        auto &preset   = (*m_catalog)[slot];
        auto  expected = play_graph(preset, preset.graph, preset.effects.values, sound);
        EXPECT_EQ(count_differences(*m_effect, slot, sound, expected), 0u);

        // This one only makes loud bass quieter, so it leaves the noise alone.
        if (m_catalog->title(slot) != "Bass Compressor")
        {
            EXPECT_NE(expected, sound);
        }
    }
}

// They're made for one channel, so their reverb is in the middle instead of spread left and right. We found that they sounded wrong in two.
TEST_F(DeadlockTest, PlaysInteriorsInTheMiddle)
{
    // Only on the left, so the reverb has to come from both sides put together.
    auto sound = make_noise(BLOCK_FRAMES * 20);
    for (auto &&frame : sound)
    {
        frame.right = 0;
    }

    std::set<std::string> titles{};
    for (auto &&slot : m_slots)
    {
        SCOPED_TRACE(m_catalog->label(slot));
        titles.emplace(m_catalog->title(slot));

        auto &preset = (*m_catalog)[slot];
        auto  result = play_graph(preset, preset.graph, preset.effects.values, sound);

        // The sound itself stays where it is, so take it out.
        std::ranges::transform(
            result,
            sound,
            result.begin(),
            [](auto &&frame, auto &&input) { return StereoSample{.left = frame.left - input.left, .right = frame.right}; }
        );
        EXPECT_TRUE(std::ranges::all_of(result, [](auto &&frame) { return frame.left == frame.right; }));
        EXPECT_TRUE(std::ranges::any_of(result, [](auto &&frame) { return frame.left != 0; }));
    }

    EXPECT_EQ(titles, (std::set<std::string>{"Interior Small", "Interior Medium", "Interior Large"}));
}

// They aren't in its preset file. The reader comes from Counter-Strike 2, since the game's own only works while it runs.
TEST_F(VMixTest, ReadsThePresetsInAlyxsMix)
{
    if (is_missing(HALF_LIFE_ALYX_APP_ID))
    {
        GTEST_SKIP() << "Half-Life: Alyx isn't installed.";
    }

    for (std::size_t i{}; i < KNOWN_PRESETS.size(); ++i)
    {
        auto &known = KNOWN_PRESETS[i];
        if (known.game == PresetGame::HalfLifeAlyx)
        {
            auto &preset = (*m_catalog)[i];
            EXPECT_NE(preset.engine_preset, 0) << known.name;
            EXPECT_EQ(preset.identity.fingerprint, known.fingerprint) << known.name;
        }
    }
}

// The plugin still finds one with other settings by its number, so only this notices when the list needs new ones.
TEST_F(VMixTest, KnowsEveryEffectByItsSettings)
{
    for (auto &&slot : m_slots)
    {
        ASSERT_LT(slot, KNOWN_PRESETS.size()) << m_catalog->label(slot);
        EXPECT_EQ((*m_catalog)[slot].identity.fingerprint, KNOWN_PRESETS[slot].fingerprint) << m_catalog->label(slot);
    }
}

// Otherwise, its `tier0.dll` puts its own crash handler back on every crash, even if something catches it. That one writes a dump into the current
// folder and ends the process.
TEST_F(VMixTest, KeepsTheCrashHandler)
{
    auto  handler  = [](EXCEPTION_POINTERS *) -> LONG { return EXCEPTION_CONTINUE_SEARCH; };
    auto *original = SetUnhandledExceptionFilter(handler);
    auto  crash    = []
    {
        *(volatile std::int32_t *)8 = 0;

        return true;
    };
    {
        auto bin_directory = find_steam_app(COUNTER_STRIKE_2_APP_ID).value() / "game" / "bin" / "win64";
        auto tier0         = Library::hold(bin_directory / "tier0.dll");
        EXPECT_NE(tier0.module(), nullptr);
        EXPECT_EQ(SetUnhandledExceptionFilter(handler), handler);
        EXPECT_FALSE(run_guarded(crash));

        auto mix    = VMix::load(bin_directory);
        auto reader = GraphReader::load(bin_directory);
        EXPECT_TRUE(mix);
        EXPECT_TRUE(reader);
        EXPECT_EQ(SetUnhandledExceptionFilter(handler), handler);
        EXPECT_FALSE(run_guarded(crash));
    }

    EXPECT_EQ(SetUnhandledExceptionFilter(original), handler);
}

// With flat settings, a recorded reverb only has to be the recording itself.
TEST_F(VMixTest, PlaysTheWholeRecording)
{
    // The recordings are all in its files.
    if (is_missing(DEADLOCK_APP_ID))
    {
        GTEST_SKIP() << "Deadlock isn't installed.";
    }

    constexpr auto FLAT_KNOBS = std::to_array<std::pair<std::string_view, float>>({{"Volume", 0.0f}, {"Low", 0.0f}, {"Mid", 0.0f}, {"High", 0.0f}});
    std::size_t    recording_count{};
    for (auto &&slot : m_slots)
    {
        SCOPED_TRACE(m_catalog->label(slot));

        auto &preset = (*m_catalog)[slot];
        if (preset.effects.types[0] != ProcessorType::MixConvolution)
        {
            continue;
        }

        ++recording_count;
        auto values = preset.effects.values;
        for (auto &&knob : find_knobs(ProcessorType::MixConvolution, values.processors[0]))
        {
            auto flat = std::ranges::find(FLAT_KNOBS, knob.name, &std::pair<std::string_view, float>::first);
            if (flat != FLAT_KNOBS.end())
            {
                values.processors[0][knob.value] = flat->second;
            }
        }

        // The game works on this many samples at once.
        constexpr std::size_t LATE_BY = BLOCK_FRAMES * 4;

        // The game stops the last bit early by as much as it's late, so this ends there too.
        auto                     &recording = *preset.graph.recordings[0];
        std::vector<StereoSample> sound(recording.left.size() / BLOCK_FRAMES * BLOCK_FRAMES);
        ASSERT_GT(sound.size(), LATE_BY);

        constexpr std::int32_t CLICK = 20000;
        sound[0]                     = {.left = CLICK, .right = -CLICK};
        ASSERT_TRUE(preset.mix->try_graph(preset.graph, values, sound));

        std::int32_t largest_difference{};
        for (std::size_t i{}; i + LATE_BY < sound.size(); ++i)
        {
            auto left          = (std::int32_t)std::lround(recording.left[i] * CLICK);
            auto right         = (std::int32_t)std::lround(recording.right[i] * -CLICK);
            largest_difference = std::max({largest_difference, std::abs(sound[i + LATE_BY].left - left), std::abs(sound[i + LATE_BY].right - right)});
        }

        EXPECT_LE(largest_difference, 1);
    }

    EXPECT_GE(recording_count, 4u);
}

TEST(RecordingTest, RejectsDamagedFiles)
{
    auto missing = find_missing_base();
    if (!missing.empty())
    {
        GTEST_SKIP() << missing;
    }

    auto directory = find_engine_directory();
    ASSERT_TRUE(directory) << directory.error().message;
    auto reader = RecordingReader::load(directory.value());
    ASSERT_TRUE(reader) << reader.error();

    // The first four bytes say where the sound starts.
    for (auto &&file :
         {std::string{},
          std::string{"\x04\0", 2},
          std::string{"\xFF\xFF\xFF\xFF", 4},
          std::string{"\x04\0\0\0LAME", 8},
          "\x04"s + std::string(5000, '\0')})
    {
        EXPECT_FALSE(reader->read(file)) << file.size();
    }
}

// A new reverb takes a moment to create, so there has to be one ready when the sound starts over.
TEST_F(VMixTest, StartsOverWithItsReverb)
{
    auto large_room = find_slot([](auto &&preset) { return preset.identity.name == "Large Room"; });
    ASSERT_NE(large_room, 0u);

    auto sound       = make_silence(BLOCK_FRAMES * 20);
    sound[0].front() = 0.5f;
    sound[1].front() = 0.5f;
    m_effect->prepare(ENGINE_SAMPLE_RATE, {.preset = large_room});
    auto expected = run(*m_effect, sound);

    bool is_same{};
    for (std::size_t i{}; i < 200 && !is_same; ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
        m_effect->clear();
        is_same = run(*m_effect, sound) == expected;
    }

    EXPECT_TRUE(is_same);
}

// We found that the games play their reverbs next to the sound. Without it, everything would be as late as the first echo.
TEST_F(VMixTest, PlaysTheSoundNextToItsReverb)
{
    auto large_room = find_slot([](auto &&preset) { return preset.identity.name == "Large Room"; });
    ASSERT_NE(large_room, 0u);

    auto &preset     = (*m_catalog)[large_room];
    auto  graph      = preset.graph;
    graph.adds_input = false;

    auto sound  = make_noise(BLOCK_FRAMES * 20);
    auto result = play_graph(preset, preset.graph, preset.effects.values, sound);
    auto reverb = play_graph(preset, graph, preset.effects.values, sound);
    std::ranges::transform(
        reverb,
        sound,
        reverb.begin(),
        [](auto &&frame, auto &&input) { return StereoSample{.left = frame.left + input.left, .right = frame.right + input.right}; }
    );
    EXPECT_EQ(result, reverb);

    // Effects like this one replace the sound instead.
    auto voice_chat = find_slot([](auto &&other) { return other.identity.name == "Voice Chat"; });
    ASSERT_NE(voice_chat, 0u);
    EXPECT_FALSE((*m_catalog)[voice_chat].graph.adds_input);
}

TEST_F(VMixTest, RunsEffectsInAnotherOrder)
{
    std::size_t reordered_count{};
    std::size_t between_count{};
    std::size_t changed_count{};
    for (auto &&slot : m_slots)
    {
        SCOPED_TRACE(m_catalog->label(slot));

        auto &preset = (*m_catalog)[slot];
        auto  play   = [&](const PresetValues &values, const std::vector<StereoSample> &sound)
        { return play_graph(preset, preset.graph, values, sound); };

        auto changed = preset.effects;
        auto place   = changed.add(ProcessorType::MixFilter);
        if (!changed.can_reorder || !place)
        {
            continue;
        }

        ++reordered_count;

        auto only_filter = changed.values;
        std::ranges::fill_n(only_filter.is_off.begin(), (std::ptrdiff_t)place.value(), true);

        // Moving it to the front has to sound like filtering the sound first.
        auto first  = changed.values;
        auto filter = std::ranges::find(first.order, place.value());
        std::rotate(first.order.begin(), filter, filter + 1);

        auto sound = make_noise(BLOCK_FRAMES * 20);
        EXPECT_TRUE(play(first, sound) == play(preset.effects.values, play(only_filter, sound)));
        EXPECT_TRUE(play(changed.values, sound) == play(only_filter, play(preset.effects.values, sound)));

        if (place.value() < 2)
        {
            continue;
        }

        ++between_count;

        // Right before the last one, it's in the middle of the preset.
        auto between = changed.values;
        std::swap(between.order[place.value()], between.order[place.value() - 1]);
        EXPECT_FALSE(play(between, sound) == play(first, sound));
        EXPECT_FALSE(play(between, sound) == play(changed.values, sound));

        // The preset's own effects trade places. That makes no difference between effects like an echo and a diffusor.
        auto reversed = preset.effects.values;
        std::ranges::reverse(std::span{reversed.order}.first(place.value()));
        changed_count += play(reversed, sound) != play(preset.effects.values, sound) ? 1 : 0;
    }

    EXPECT_GT(reordered_count, 0u);
    EXPECT_GT(between_count, 0u);
    EXPECT_GT(changed_count, 0u);
}

// Every change makes a new chain, which has no sound in it yet. We found that this cut off the old one's tail.
TEST_F(VMixTest, KeepsItsTailWhenAKnobMoves)
{
    EXPECT_GT(count_kept_tails(*m_effect, m_slots), 0u);
}

// We found that moving a knob cut off the echoes of everything that played more than two seconds ago.
TEST_F(VMixTest, KeepsOldEchoesWhenAKnobMoves)
{
    EXPECT_GT(count_kept_echoes(*m_effect, m_slots), 0u);
}

TEST_F(VMixTest, ReplaysEnoughForTheWholeTail)
{
    EXPECT_GT(count_full_tails(*m_catalog, m_slots), 0u);
}

TEST_F(DeadlockTest, ReplaysEnoughForTheWholeTail)
{
    EXPECT_GT(count_full_tails(*m_catalog, m_slots), 0u);
}

// Every value is out of date by the time its chain is ready, and the sound has to follow anyway.
TEST_F(VMixTest, FollowsAKnobThatKeepsMoving)
{
    auto unchanged = Effect::load();
    ASSERT_TRUE(unchanged) << unchanged.error();

    auto slot = find_slot([](auto &&preset) { return preset.effects.types[0] == ProcessorType::MixDelay; });
    ASSERT_NE(slot, 0u);

    auto values   = (*m_catalog)[slot].effects.values;
    auto knobs    = find_knobs(ProcessorType::MixDelay, values.processors[0]);
    auto feedback = std::ranges::find(knobs, "Feedback", &PresetKnob::name);
    ASSERT_NE(feedback, knobs.end());

    m_effect->prepare(ENGINE_SAMPLE_RATE, {.preset = slot});
    unchanged.value()->prepare(ENGINE_SAMPLE_RATE, {.preset = slot});

    StereoAudio sound{std::vector<float>(BLOCK_FRAMES, 0.25f), std::vector<float>(BLOCK_FRAMES, 0.25f)};
    bool        is_different{};
    for (std::size_t i{}; i < 100; ++i)
    {
        values.processors[0][feedback->value] = 0.1f + (float)i * 0.001f;
        m_effect->set({.preset = slot, .preset_values = values});
        is_different |= run(*m_effect, sound) != run(*unchanged.value(), sound);

        // About as long as a block takes in a DAW.
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }

    EXPECT_TRUE(is_different);
}

// The old preset used to go into the new reverb while they faded, and rang on in there.
TEST_F(VMixTest, OldPresetStaysOutOfTheReverb)
{
    auto old_slot = std::ranges::find_if(
        std::views::iota(std::size_t{}, PRESET_SLOT_COUNT), [&](std::size_t i) { return (*m_catalog)[i].identity.name == "Pitch Down"; }
    );
    ASSERT_NE(old_slot, std::views::iota(std::size_t{}, PRESET_SLOT_COUNT).end());

    // Changes from `slot` to the reverb, and returns the sound from right after the fade.
    auto play_from = [&](std::size_t slot)
    {
        EffectSettings settings{.preset = slot};
        m_effect->prepare(44100.0, settings, true);
        auto change = [&](std::size_t i)
        {
            settings.preset = i < 100 ? slot : m_slots.front();
            m_effect->set(settings);
        };

        constexpr std::size_t PART_FRAMES = 512;
        auto                  output      = play_sine(*m_effect, 200, PART_FRAMES, 1000.0, change);

        return std::vector(output.begin() + (std::ptrdiff_t)(100 + FADE_BLOCKS + 4) * PART_FRAMES, output.end());
    };

    EXPECT_TRUE(play_from(*old_slot) == play_from(0));
}

TEST_F(VMixTest, ChangesReverbsWithoutClicks)
{
    // Offline, every reverb starts right away instead of when it has been created.
    m_effect->prepare(ENGINE_SAMPLE_RATE, {}, true);

    // Each one plays after the one before it, and the last goes back to no preset. The oscillators make noise that jumps around by itself, so this
    // can't tell it from a click.
    auto slots = m_slots;
    std::erase_if(slots, [&](std::size_t slot) { return std::ranges::contains((*m_catalog)[slot].effects.types, ProcessorType::MixOscillator); });
    slots.emplace_back(0);

    // Some of them are louder than what goes in, but a click would jump by about as much as the whole wave.
    auto audio = play_sine(*m_effect, slots.size(), BLOCK_FRAMES * 12, 200.0, [&](std::size_t i) { m_effect->set({.preset = slots[i]}); });
    EXPECT_GT(largest_step(audio), 0.0f);
    EXPECT_LT(largest_step(audio), 0.06f);
}

TEST_F(VMixTest, RejectsValuesThatBreakAReverb)
{
    // One that starts with an echo.
    auto slot = find_slot([](auto &&preset) { return preset.effects.types[0] == ProcessorType::MixDelay; });
    ASSERT_NE(slot, 0u);

    auto         &preset = (*m_catalog)[slot];
    PresetChecker checker{};
    EXPECT_EQ(checker.check(*m_catalog, slot, preset.effects.values), PresetCheck::Works);

    auto knobs    = find_knobs(ProcessorType::MixDelay, preset.effects.values.processors[0]);
    auto feedback = std::ranges::find(knobs, "Feedback", &PresetKnob::name);
    ASSERT_NE(feedback, knobs.end());

    // Every echo would be louder than the one before it.
    auto broken                           = preset.effects.values;
    broken.processors[0][feedback->value] = 6.0f;
    EXPECT_EQ(checker.check(*m_catalog, slot, broken), PresetCheck::Refused);

    // One bad reverb doesn't break the ones after it.
    EXPECT_EQ(checker.check(*m_catalog, slot, preset.effects.values), PresetCheck::Works);
}

// The game ignores some settings depending on the others, so a knob can be there without doing anything. Some only work with the preset's own values,
// and some only with the others in the middle.
TEST_F(VMixTest, EveryKnobChangesTheSound)
{
    Random                    noise{};
    std::vector<StereoSample> sound(BLOCK_FRAMES * 100);
    for (auto &&frame : sound)
    {
        frame = {.left = noise.next(-16000, 16000), .right = noise.next(-16000, 16000)};
    }

    std::map<std::pair<ProcessorType, std::string_view>, bool> knob_works{};
    for (auto &&slot : m_slots)
    {
        auto &preset = (*m_catalog)[slot];
        auto  play   = [&](const PresetValues &values)
        {
            auto output = sound;
            if (!preset.mix->try_graph(preset.graph, values, output))
            {
                output.clear();
            }

            return output;
        };

        for (std::size_t i{}; i < preset.effects.types.size(); ++i)
        {
            auto type  = preset.effects.types[i];
            auto knobs = find_knobs(type, preset.effects.values.processors[i]);

            auto middle = preset.effects.values;
            for (auto &&knob : knobs)
            {
                middle.processors[i][knob.value] =
                    knob.is_logarithmic ? std::sqrt(knob.minimum * knob.maximum) : (knob.minimum + knob.maximum) / 2.0f;
            }

            for (auto &&knob : knobs)
            {
                auto changes = [&](PresetValues values)
                {
                    values.processors[i][knob.value] = knob.minimum;
                    auto lowest                      = play(values);
                    values.processors[i][knob.value] = knob.maximum;
                    auto highest                     = play(values);

                    return !lowest.empty() && !highest.empty() && lowest != highest;
                };

                auto &works = knob_works[{type, knob.name}];
                works       = works || changes(preset.effects.values) || changes(middle);
            }
        }
    }

    for (auto &&[knob, works] : knob_works)
    {
        EXPECT_TRUE(works) << effect_name(knob.first) << ": " << knob.second;
    }
}

TEST_F(VMixTest, RejectsDamagedFiles)
{
    auto game  = find_steam_app(COUNTER_STRIKE_2_APP_ID).value() / "game";
    auto files = Vpk::open(game / "csgo" / "pak01_dir.vpk").and_then([](auto &&vpk) { return vpk.read_all("sounds/graphs/reverb_", ".vmix_c"); });
    ASSERT_TRUE(files) << files.error();
    ASSERT_FALSE(files->empty());

    auto reader = GraphReader::load(game / "bin" / "win64");
    ASSERT_TRUE(reader) << reader.error();

    auto &file = files->begin()->second;
    EXPECT_FALSE(reader->read(""));
    EXPECT_FALSE(reader->read("Not a graph at all, just some text that is a bit longer than the header of a real one."));
    for (std::size_t i{}; i < file.size(); i += 1 + file.size() / 64)
    {
        EXPECT_FALSE(reader->read(std::string_view{file}.substr(0, i))) << i;
    }

    // Changed bytes can still make a valid graph, so this only has to survive them.
    Random random{};
    for (std::size_t i{}; i < 300; ++i)
    {
        auto damaged = file;
        for (std::size_t j{}; j < 4; ++j)
        {
            damaged[(std::size_t)random.next(0, (std::int32_t)damaged.size() - 1)] = (char)random.next(0, 255);
        }

        auto graph = reader->read(damaged);
        if (graph)
        {
            (void)(*m_catalog)[m_slots.front()].mix->prepare(graph.value());
        }
    }

    EXPECT_TRUE(reader->read(file));
}

// Its movement used to fade in with jumps, so the first note after every start crackled.
TEST_F(DeadlockTest, StartsTheFlangerWithoutCrackling)
{
    auto &preset   = (*m_catalog)[m_slots.front()];
    auto *addition = preset.effects.find_addition(ProcessorType::MixFlanger);
    ASSERT_NE(addition, nullptr);

    // Only the flanger is on, in the first free place.
    auto values = preset.effects.values;
    auto place  = (std::size_t)(std::ranges::find(preset.effects.types, ProcessorType::None) - preset.effects.types.begin());
    ASSERT_LT(place, MAX_PROCESSOR_COUNT);
    std::fill_n(values.is_off.begin(), place, true);
    values.added[place]      = ProcessorType::MixFlanger;
    values.processors[place] = addition->values;
    for (auto &&[name, value] : {std::pair{"Time", 15.0f}, std::pair{"Rate", 10.0f}, std::pair{"Depth", 0.5f}, std::pair{"Feedback", -20.0f}})
    {
        auto knobs = find_knobs(ProcessorType::MixFlanger, values.processors[place]);
        auto knob  = std::ranges::find(knobs, name, &PresetKnob::name);
        ASSERT_NE(knob, knobs.end());
        values.processors[place][knob->value] = value;
    }

    // Silence first, since the flanger doesn't start before the sound does.
    constexpr std::size_t SILENT_FRAMES = BLOCK_FRAMES * 10;
    constexpr std::size_t START_FRAMES  = BLOCK_FRAMES * 14;

    std::vector<StereoSample> sound(SILENT_FRAMES + START_FRAMES * 3);
    for (std::size_t i = SILENT_FRAMES; i < sound.size(); ++i)
    {
        auto time   = (float)(i - SILENT_FRAMES);
        auto sample = (std::int32_t)(8000.0f * std::min(1.0f, time / 1000.0f) * std::sin(time * 0.03f));
        sound[i]    = {.left = sample, .right = sample};
    }

    std::vector<float> audio{};
    for (auto &&frame : play_graph(preset, preset.graph, values, sound))
    {
        audio.emplace_back((float)frame.left);
    }

    EXPECT_EQ(largest_step(std::span{audio}.first(SILENT_FRAMES)), 0.0f);

    // A crackle bends the sound much more sharply than a sine does.
    std::adjacent_difference(audio.begin(), audio.end(), audio.begin());
    std::adjacent_difference(audio.begin(), audio.end(), audio.begin());
    auto sharpest_bend = [](std::span<float> bends)
    { return std::ranges::max(bends | std::views::transform([](float bend) { return std::abs(bend); })); };
    auto later = sharpest_bend(std::span{audio}.last(START_FRAMES));
    EXPECT_GT(later, 0.0f);
    EXPECT_LT(sharpest_bend(std::span{audio}.subspan(SILENT_FRAMES, START_FRAMES)), later * 3.0f);
}
