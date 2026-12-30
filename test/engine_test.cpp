// These run the real engine, so they skip if neither Team Fortress 2 nor the Source SDK is installed. They run both if both are there, and also the
// engine and presets of Counter-Strike: Source.

#include "effect/block.hpp"
#include "engine/engine.hpp"
#include "engine/library.hpp"
#include "engine/steam.hpp"
#include "engine/vpk.hpp"
#include "helpers.hpp"
#include "utility.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

// clang-format off
#include <Windows.h>
#include <Psapi.h>
// clang-format on

using namespace source_dsp;

namespace
{

struct Game
{
    std::string           name{};
    std::filesystem::path bin_directory{};
};

struct PresetFile
{
    std::string name{};
    std::string text{};
};

auto private_bytes() noexcept
{
    PROCESS_MEMORY_COUNTERS_EX counters{};
    GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&counters, sizeof(counters));

    return counters.PrivateUsage;
}

class EngineTest : public testing::Test
{
protected:
    void SetUp() override
    {
        auto missing = find_missing_base();
        if (!missing.empty())
        {
            GTEST_SKIP() << missing;
        }

        auto team_fortress = find_steam_app(TEAM_FORTRESS_2_APP_ID);
        if (team_fortress)
        {
            m_games.emplace_back("TF2", team_fortress.value() / "bin" / "x64");
            add_presets("HL2", team_fortress.value() / "hl2" / "hl2_misc_dir.vpk");
            add_presets("TF2", team_fortress.value() / "tf" / "tf2_misc_dir.vpk");
        }

        // The plugin uses Team Fortress 2's engine if both are there, but other people only have this one.
        auto sdk = find_steam_app(SOURCE_SDK_APP_ID);
        if (sdk)
        {
            m_games.emplace_back("SDK", sdk.value() / "bin" / "x64");
            auto text = read_file(sdk.value() / "hl2" / "scripts" / "dsp_presets.txt");
            ASSERT_TRUE(text) << text.error();
            m_preset_files.emplace_back("SDK", std::move(text.value()));
        }

        ASSERT_FALSE(m_games.empty());

        auto counter_strike = find_steam_app(COUNTER_STRIKE_SOURCE_APP_ID);
        if (counter_strike)
        {
            m_games.emplace_back("CSS", counter_strike.value() / "bin" / "x64");
            add_presets("CSS", counter_strike.value() / "cstrike" / "cstrike_pak_dir.vpk");
        }

        Random random{};
        for (auto &&frame : m_noise)
        {
            frame = {.left = random.next(-8000, 8000), .right = random.next(-8000, 8000)};
        }
    }

    void add_presets(std::string name, const std::filesystem::path &archive)
    {
        auto text = Vpk::open(archive).and_then([](auto &&vpk) { return vpk.read("scripts/dsp_presets.txt"); });
        ASSERT_TRUE(text) << text.error();
        m_preset_files.emplace_back(std::move(name), std::move(text.value()));
    }

    static std::unique_ptr<Engine> load(const Game &game, const PresetFile &presets)
    {
        auto engine = Engine::load(game.bin_directory, {presets.text});
        if (!engine)
        {
            ADD_FAILURE() << game.name << " with " << presets.name << " presets. " << engine.error();

            return nullptr;
        }

        return std::move(engine.value());
    }

    auto render(Engine &engine, std::int32_t preset) const
    {
        engine.restart_random();

        auto audio = m_noise;
        auto slot  = engine.allocate(preset);
        for (std::size_t i{}; i < audio.size(); i += BLOCK_FRAMES)
        {
            engine.process(slot, std::span{audio}.subspan(i, std::min(BLOCK_FRAMES, audio.size() - i)));
        }

        engine.release(slot);

        return audio;
    }

    std::vector<Game>         m_games{};
    std::vector<PresetFile>   m_preset_files{};
    std::vector<StereoSample> m_noise{std::vector<StereoSample>(ENGINE_SAMPLE_RATE / 2)};
};

} // namespace

TEST(LibraryTest, ExplainsWindowsErrors)
{
    // The text depends on the language of Windows, but it never ends with a line break.
    auto message = windows_error_message(ERROR_MOD_NOT_FOUND);
    ASSERT_FALSE(message.empty());
    EXPECT_FALSE(message.starts_with("Windows error")) << message;
    EXPECT_FALSE(message.ends_with('\n')) << message;

    // Nothing uses this one.
    EXPECT_EQ(windows_error_message(0xFFFFFFF0), "Windows error 4294967280.");
}

TEST_F(EngineTest, RunsEveryPresetRepeatably)
{
    for (auto &&game : m_games)
    {
        for (auto &&presets : m_preset_files)
        {
            auto engine = load(game, presets);
            ASSERT_NE(engine, nullptr);

            std::int32_t changed_count{};
            for (std::int32_t i{}; i < engine->preset_count(); ++i)
            {
                auto audio     = render(*engine, i);
                changed_count += audio != m_noise ? 1 : 0;
                EXPECT_EQ(audio, render(*engine, i)) << game.name << " with " << presets.name << " preset " << i;
            }

            // Preset 0 is the engine's bypass.
            EXPECT_EQ(render(*engine, 0), m_noise);
            EXPECT_GT(changed_count, engine->preset_count() / 2);
            std::printf(
                "%s with %s presets, %d ran, %d changed the audio\n", game.name.c_str(), presets.name.c_str(), engine->preset_count(), changed_count
            );
        }
    }
}

// Measured by calling the functions of the game directly.
TEST_F(EngineTest, PlacesSoundsLikeTheGame)
{
    struct Expected
    {
        SoundPosition position{};
        float         left{};
        float         right{};
    };

    // This is -3.3 dB.
    constexpr auto NEAR_FADE = 0.684f;
    for (auto &&game : m_games)
    {
        auto engine = load(game, m_preset_files[0]);
        ASSERT_NE(engine, nullptr);
        for (auto &&[position, left, right] : std::to_array<Expected>({
                 {.position = {.degrees = 0.0f, .distance = 12.0f, .decibels = 75.0f, .has_headphones = false}, .left = 164.8f, .right = 164.8f},
                 {.position = {.degrees = 30.0f, .distance = 12.0f, .decibels = 75.0f, .has_headphones = false}, .left = 59.3f, .right = 237.8f},
                 {.position = {.degrees = -30.0f, .distance = 12.0f, .decibels = 75.0f, .has_headphones = false}, .left = 237.8f, .right = 59.3f},
                 {.position = {.degrees = 90.0f, .distance = 12.0f, .decibels = 75.0f, .has_headphones = false}, .left = 0.0f, .right = 255.0f},
                 {.position = {.degrees = 180.0f, .distance = 12.0f, .decibels = 75.0f, .has_headphones = false}, .left = 123.6f, .right = 123.6f},
                 {.position = {.degrees = 30.0f, .distance = 12.0f, .decibels = 75.0f, .has_headphones = true}, .left = 117.2f, .right = 206.1f},
                 {.position = {.degrees = 180.0f, .distance = 12.0f, .decibels = 75.0f, .has_headphones = true}, .left = 164.8f, .right = 164.8f},
                 {.position = {.degrees = 90.0f, .distance = 300.0f, .decibels = 75.0f, .has_headphones = false},
                  .left     = 0.0f,
                  .right    = 255.0f * NEAR_FADE},
                 {.position = {.degrees = 90.0f, .distance = 300.0f, .decibels = 90.0f, .has_headphones = false}, .left = 0.0f, .right = 255.0f},
             }))
        {
            auto volume = engine->volume_at(position);
            EXPECT_NEAR(volume.left * 255.0f, left, 1.5f) << game.name << ", " << position.degrees << " degrees, " << position.distance;
            EXPECT_NEAR(volume.right * 255.0f, right, 1.5f) << game.name << ", " << position.degrees << " degrees, " << position.distance;
        }
    }
}

// The preset's numbers here are the mix up close, the mix far away, the loudness of a quiet sound and how much of the mix it gets.
TEST_F(EngineTest, MixesRoomsInLikeTheGame)
{
    struct Expected
    {
        float distance{};
        float decibels{};
        float level{};
    };

    for (auto &&game : m_games)
    {
        auto engine = load(game, {.name = "room", .text = "{ 0 LINEAR 0.2 0.7 0 0 80 0.5 { 0 0 0 0 } }"});
        ASSERT_NE(engine, nullptr);
        for (auto &&[distance, decibels, level] : std::to_array<Expected>({
                 {.distance = 0.0f, .decibels = 90.0f, .level = 0.2f},
                 {.distance = 720.0f, .decibels = 90.0f, .level = 0.45f},
                 {.distance = 1440.0f, .decibels = 90.0f, .level = 0.7f},
                 {.distance = 3600.0f, .decibels = 90.0f, .level = 0.7f},
                 {.distance = 720.0f, .decibels = 80.9f, .level = 0.225f},
                 {.distance = 720.0f, .decibels = 81.0f, .level = 0.45f},
             }))
        {
            EXPECT_NEAR(engine->room_level(0, {.distance = distance, .decibels = decibels}), level, 0.001f)
                << game.name
                << ", "
                << distance
                << ", "
                << decibels;
        }
    }
}

// The game puts the average of its neighbors in front of every sample, and remembers the last one for the next call.
TEST_F(EngineTest, DoublesTheSampleRateLikeTheGame)
{
    for (auto &&game : m_games)
    {
        auto engine = load(game, m_preset_files.front());
        ASSERT_NE(engine, nullptr);

        Engine::UpsampleMemory      memory{};
        std::array<StereoSample, 4> first{{{.left = 100, .right = -100}, {.left = 300, .right = -500}}};
        engine->upsample(first, memory);
        EXPECT_EQ(
            first,
            (std::array<StereoSample, 4>{
                {{.left = 50, .right = -50}, {.left = 100, .right = -100}, {.left = 200, .right = -300}, {.left = 300, .right = -500}}
            })
        ) << game.name;

        std::array<StereoSample, 4> second{{{.left = 500, .right = 500}, {.left = 0, .right = 0}}};
        engine->upsample(second, memory);
        EXPECT_EQ(
            second,
            (std::array<StereoSample, 4>{
                {{.left = 400, .right = 0}, {.left = 500, .right = 500}, {.left = 250, .right = 250}, {.left = 0, .right = 0}}
            })
        ) << game.name;
    }
}

// Copies of the engine share `vstdlib.dll`, so without its own generator, each engine changes the others' modulation.
TEST_F(EngineTest, ThreadsMatchRunningAlone)
{
    for (auto &&game : m_games)
    {
        constexpr std::size_t THREAD_COUNT = 4;
        auto                 &presets      = m_preset_files.back();

        std::vector<std::vector<StereoSample>> expected{};
        {
            auto engine = load(game, presets);
            ASSERT_NE(engine, nullptr);
            for (std::int32_t i{}; i < engine->preset_count(); ++i)
            {
                expected.emplace_back(render(*engine, i));
            }
        }

        std::vector<std::unique_ptr<Engine>> engines{};
        for (std::size_t i{}; i < THREAD_COUNT; ++i)
        {
            engines.emplace_back(load(game, presets));
            ASSERT_NE(engines.back(), nullptr);
        }

        std::vector<std::int32_t> mismatch_counts(THREAD_COUNT);
        {
            std::vector<std::jthread> threads{};
            for (std::size_t i{}; i < THREAD_COUNT; ++i)
            {
                threads.emplace_back(
                    [&, i]
                    {
                        for (std::int32_t j{}; j < engines[i]->preset_count(); ++j)
                        {
                            mismatch_counts[i] += render(*engines[i], j) != expected[(std::size_t)j] ? 1 : 0;
                        }
                    }
                );
            }
        }

        EXPECT_EQ(mismatch_counts, std::vector<std::int32_t>(THREAD_COUNT)) << game.name;
    }
}

// A slot copies its preset when it's allocated, so a change is only heard in slots that start after it.
TEST_F(EngineTest, ChangesParametersForNewSlots)
{
    PresetFile presets{
        .name = "delay",
        .text = "{ 0 LINEAR 0.2 0.7 0.0 0.0 80 0.5 { 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 } }\n"
                "{ 1 LINEAR 0.2 0.7 0.0 0.0 80 0.5 { DLY PLAIN 250.0 0.5 1.0 LP 0 0 LO 0 0 0 } }\n"
                "{ 2 LINEAR 0.2 0.7 0.0 0.0 80 0.5 { DLY PLAIN 250.0 0.5 1.0 LP 0 0 LO 0 0 0 } }\n"
    };

    for (auto &&game : m_games)
    {
        auto engine = load(game, presets);
        ASSERT_NE(engine, nullptr);

        auto old_slot = engine->allocate(1);

        constexpr std::int32_t DELAY_TIME_PARAMETER = 1;
        engine->set_parameter(1, 0, DELAY_TIME_PARAMETER, 100.0f);
        auto new_slot = engine->allocate(1);

        for (auto &&[slot, expected_milliseconds] : {std::pair{old_slot, 250.0}, std::pair{new_slot, 100.0}})
        {
            std::vector<StereoSample> audio(ENGINE_SAMPLE_RATE / 2);
            audio.front() = {.left = 10000, .right = 10000};
            for (std::size_t i{}; i < audio.size(); i += BLOCK_FRAMES)
            {
                engine->process(slot, std::span{audio}.subspan(i, std::min(BLOCK_FRAMES, audio.size() - i)));
            }

            // Skips the dry sound, which this delay includes.
            auto echo = std::ranges::find_if(audio.begin() + 100, audio.end(), [](auto &&frame) { return std::abs(frame.left) > 1000; });
            EXPECT_NEAR(echo - audio.begin(), ENGINE_SAMPLE_RATE * expected_milliseconds / 1000.0, 2) << game.name;

            engine->release(slot);
        }
    }
}

// Adding long delays to a big preset could crash the plugin.
TEST_F(EngineTest, RefusesPresetsThatOnlyFitOnce)
{
    // The engine only has a fixed number of delays, and a second slot with all of these doesn't get enough.
    constexpr std::string_view REVERB = "{ RVA 240 50 12 0.97 2.4 1600 1 0 2 0 0 0 0 0 0 0.3 }";
    constexpr std::string_view DELAY  = "{ DLY PLAIN 1000 0.9 1.0 LP 4000 0 LO 0 0 0 }";

    PresetFile presets{
        .name = "test",
        .text = std::format("{{ 0 LINEAR 1 1 0 0 0 0 {{ 0 0 0 0 }} }}\n{{ 1 LINEAR 1 1 0 0 0 0 {0} {0} {1} {1} {1} }}\n", REVERB, DELAY),
    };
    for (auto &&game : m_games)
    {
        SCOPED_TRACE(game.name);

        auto engine = load(game, presets);
        ASSERT_NE(engine, nullptr);

        auto slot = engine->allocate(1);
        EXPECT_GE(slot, 0);
        EXPECT_EQ(engine->allocate(1), -1);

        // A slot that didn't fit leaves the sound alone.
        std::vector<StereoSample> audio(BLOCK_FRAMES, {.left = 1000, .right = -1000});
        engine->process(-1, audio);
        EXPECT_TRUE(std::ranges::all_of(audio, [](auto &&frame) { return frame.left == 1000 && frame.right == -1000; }));

        engine->release(slot);
        EXPECT_FALSE(engine->try_preset(1, audio));

        // It has to give back the slot that did fit.
        slot = engine->allocate(1);
        EXPECT_GE(slot, 0);
        engine->release(slot);
    }
}

TEST_F(EngineTest, TurnsOffAnyEffect)
{
    // The second one is like Counter-Strike's ear ringing. It adds up a branch for the sound and one for the ringing.
    PresetFile presets{
        .name = "test",
        .text = "{ 0 LINEAR 1 1 0 0 0 0 { 0 0 0 0 } }\n"
                "{ 1 LINEAR 1 1 0 0 0 0 { DFR 1.0 3 0.15 } { FLT LP 1000 0 HI 0.5 } { DLY PLAIN 100 0.5 0.7 } }\n"
                "{ 2 PARALLEL4 1 1 0 0 0 0 { DFR 1.0 3 0.15 } { FLT LP 1000 0 HI 0.5 } { DFR 1.0 2 0.15 } { LFO SIN 3000.0 0.0 0.5 } }\n",
    };
    for (auto &&game : m_games)
    {
        auto engine = load(game, presets);
        ASSERT_NE(engine, nullptr);
        for (std::int32_t preset = 1; preset <= 2; ++preset)
        {
            auto own   = engine->read_preset(preset);
            auto count = (std::size_t)std::ranges::count_if(own.types, [](auto &&type) { return type != ProcessorType::None; });
            ASSERT_EQ(count, preset == 1 ? 3 : 4);

            auto play = [&](std::size_t off)
            {
                auto effects = own;
                for (std::size_t i{}; i < count; ++i)
                {
                    effects.values.is_off[i] = (off >> i & 1) != 0;
                }

                engine->write_preset(preset, effects);

                return render(*engine, preset);
            };

            for (std::size_t off{}; off < (std::size_t)1 << count; ++off)
            {
                // Each bit is an effect. The ringing ignores the sound that comes in, so the diffusor before it does nothing.
                constexpr std::size_t DIFFUSOR = 0b100;

                SCOPED_TRACE(std::format("{}, preset {}, off {:b}", game.name, preset, off));
                EXPECT_EQ(play(off) == play(0), off == 0 || (preset == 2 && off == DIFFUSOR));
            }
        }

        // The ringing plays on its own, so without it there's only silence.
        EnginePreset ringing{.types = {ProcessorType::Diffusor, ProcessorType::Filter, ProcessorType::Diffusor, ProcessorType::Oscillator}};
        ringing.values = engine->read_preset(2).values;
        for (auto &&is_off : {false, true})
        {
            ringing.values.processors[3][3] = 0.5f;
            ringing.values.is_off[3]        = is_off;
            engine->write_preset(2, ringing);

            std::vector<StereoSample> audio(BLOCK_FRAMES * 8);
            auto                      slot = engine->allocate(2);
            engine->process(slot, audio);
            engine->release(slot);
            EXPECT_EQ(std::ranges::all_of(audio, [](auto &&frame) { return frame.left == 0 && frame.right == 0; }), is_off) << game.name;
        }
    }
}

TEST_F(EngineTest, RunsEffectsInAnotherOrder)
{
    PresetFile presets{
        .name = "test",
        .text = "{ 0 LINEAR 1 1 0 0 0 0 { 0 0 0 0 } }\n"
                "{ 1 LINEAR 1 1 0 0 0 0 { DFR 1.0 3 0.15 } { FLT LP 1000 0 HI 0.5 } { DLY PLAIN 100 0.5 0.7 } }\n",
    };
    for (auto &&game : m_games)
    {
        SCOPED_TRACE(game.name);

        auto engine = load(game, presets);
        ASSERT_NE(engine, nullptr);

        auto own = engine->read_preset(1);
        EXPECT_TRUE(own.can_reorder);
        auto own_audio = render(*engine, 1);

        // The same effects, but really written in that order.
        constexpr ProcessorOrder ORDER{2, 0, 1, 3, 4, 5};

        EnginePreset written{.values = own.values};
        for (std::size_t i{}; i < ORDER.size(); ++i)
        {
            written.types[i]             = own.types[ORDER[i]];
            written.values.processors[i] = own.values.processors[ORDER[i]];
        }

        engine->write_preset(1, written);
        auto expected = render(*engine, 1);
        EXPECT_NE(expected, own_audio);

        auto moved         = own;
        moved.values.order = ORDER;
        engine->write_preset(1, moved);
        EXPECT_EQ(render(*engine, 1), expected);

        // Turning one off follows the effect and not its place.
        written.values.is_off[0] = true;
        engine->write_preset(1, written);
        expected               = render(*engine, 1);
        moved.values.is_off[2] = true;
        engine->write_preset(1, moved);
        EXPECT_EQ(render(*engine, 1), expected);
    }
}

// We found that the engine only ever plays one effect in presets of this kind.
TEST_F(EngineTest, AddsEffectsToPresetsWithOne)
{
    PresetFile presets{
        .name = "test",
        .text = "{ 0 LINEAR 1 1 0 0 0 0 { 0 0 0 0 } }\n"
                "{ 1 SIMPLE 1 1 0 0 0 0 { FLT LP 1000 0 HI 0.5 } }\n",
    };
    for (auto &&game : m_games)
    {
        SCOPED_TRACE(game.name);

        auto engine = load(game, presets);
        ASSERT_NE(engine, nullptr);

        auto own_audio = render(*engine, 1);
        auto preset    = engine->read_preset(1);
        EXPECT_TRUE(preset.can_reorder);
        EXPECT_GT(preset.limit, 1u);
        engine->write_preset(1, preset);
        EXPECT_EQ(render(*engine, 1), own_audio);

        preset.types[1]             = ProcessorType::Delay;
        preset.values.processors[1] = {0.0f, 100.0f, 0.5f, 0.7f};
        engine->write_preset(1, preset);
        EXPECT_NE(render(*engine, 1), own_audio);
    }
}

TEST_F(EngineTest, ReloadsWithoutLeftovers)
{
    for (auto &&game : m_games)
    {
        constexpr std::int64_t RELOAD_COUNT = 20;

        // `engine.dll` keeps about 1.5 MiB after every unload, even when nothing in it is called.
        constexpr std::int64_t MAX_BYTES_PER_RELOAD = 2 * 1024 * 1024;

        ASSERT_NE(load(game, m_preset_files.back()), nullptr);

        auto before = private_bytes();
        for (std::int64_t i{}; i < RELOAD_COUNT; ++i)
        {
            auto engine = load(game, m_preset_files.back());
            ASSERT_NE(engine, nullptr);
            render(*engine, 18);
        }

        auto bytes_per_reload = ((std::int64_t)private_bytes() - (std::int64_t)before) / RELOAD_COUNT;
        EXPECT_LT(bytes_per_reload, MAX_BYTES_PER_RELOAD) << game.name;
    }

    // Other programs can have the plugin open, so only look at copies from this process.
    auto            prefix = std::format("{}-", GetCurrentProcessId());
    std::error_code error{};
    for (std::filesystem::directory_iterator entry{std::filesystem::temp_directory_path() / "source-dsp", error};
         !error && entry != std::filesystem::directory_iterator{};
         entry.increment(error))
    {
        EXPECT_FALSE(entry->path().filename().string().starts_with(prefix)) << entry->path();
    }

    EXPECT_FALSE(error) << error.message();
}

TEST_F(EngineTest, RejectsBadInput)
{
    auto &bin_directory = m_games.front().bin_directory;
    EXPECT_FALSE(Engine::load(bin_directory / "missing", {"{ 0 LINEAR }"}));
    EXPECT_FALSE(Engine::load(bin_directory, {"{ 0 LINEAR"}));
    EXPECT_FALSE(Engine::load(bin_directory, {"0 LINEAR }"}));
    EXPECT_FALSE(Engine::load(bin_directory, {""}));

    // `vstdlib.dll` loads fine but has none of the engine's code.
    auto directory = std::filesystem::temp_directory_path() / "source-dsp-test";
    std::filesystem::create_directories(directory);
    for (auto &&[source, destination] : {std::pair{"vstdlib.dll", "engine.dll"}, std::pair{"tier0.dll", "tier0.dll"}})
    {
        std::filesystem::copy_file(bin_directory / source, directory / destination, std::filesystem::copy_options::overwrite_existing);
    }

    auto unknown_engine = Engine::load(directory, {"{ 0 LINEAR }"});
    ASSERT_FALSE(unknown_engine);
    EXPECT_TRUE(unknown_engine.error().contains("doesn't know")) << unknown_engine.error();

    // `tier0.dll` can stay loaded, so this may fail.
    std::error_code error{};
    std::filesystem::remove_all(directory, error);
}

// Without one, the copies used to end up in a new folder next to whatever started the plugin.
TEST(LibraryTest, NeedsTheTemporaryFolder)
{
    std::array<wchar_t, 32768> old_folder{};
    ASSERT_NE(GetEnvironmentVariable(L"TMP", old_folder.data(), old_folder.size()), 0u);

    SetEnvironmentVariable(L"TMP", L"C:\\Not A Folder?");
    auto path    = temporary_path(".dll");
    auto library = Library::load("C:/Windows/System32/version.dll");
    SetEnvironmentVariable(L"TMP", old_folder.data());
    EXPECT_TRUE(path.empty()) << path;
    EXPECT_FALSE(library);
    EXPECT_FALSE(std::filesystem::exists("source-dsp"));

    EXPECT_TRUE(temporary_path(".dll").is_absolute());
}
