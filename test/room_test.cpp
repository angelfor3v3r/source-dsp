// These run Half-Life's own code, so they skip without it.

#include "effect/block.hpp"
#include "effect/catalog.hpp"
#include "effect/effect.hpp"
#include "effect/low_rates.hpp"
#include "effect/preset_values.hpp"
#include "effect/presets.hpp"
#include "effect/room_chain.hpp"
#include "engine/engine.hpp"
#include "engine/room_code.hpp"
#include "engine/room_process.hpp"
#include "engine/steam.hpp"
#include "goldsrc_helper/goldsrc_types.hpp"
#include "helpers.hpp"
#include "utility.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// clang-format off
#include <Windows.h>
#include <TlHelp32.h>
// clang-format on

using namespace source_dsp;

namespace
{

class RoomTest : public GamePresetTest
{
protected:
    void SetUp() override
    {
        find_slots(HALF_LIFE_APP_ID, "Half-Life", [](auto &&preset) { return preset.is_room; });
    }

    auto slot_of(std::string_view name) const
    {
        return find_slot([&](auto &&preset) { return preset.identity.name == name; });
    }
};

// Ends the helper programs of this process, like a crash would.
auto end_helpers() noexcept
{
    std::size_t    count{};
    Handle         snapshot{CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)};
    PROCESSENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL is_found = Process32First(snapshot.get(), &entry); is_found != FALSE; is_found = Process32Next(snapshot.get(), &entry))
    {
        if (entry.th32ParentProcessID != GetCurrentProcessId())
        {
            continue;
        }

        Handle process{OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, entry.th32ProcessID)};
        if (process != nullptr && TerminateProcess(process.get(), 1) != FALSE)
        {
            WaitForSingleObject(process.get(), INFINITE);
            ++count;
        }
    }

    return count;
}

} // namespace

// The rooms here have the game's own values. They also have to survive being split into effects for the editor.
TEST_F(RoomTest, PlaysEveryRoomLikeTheGame)
{
    ASSERT_EQ(m_slots.size(), ROOM_COUNT - 1) << m_catalog->game_message();

    auto process = m_catalog->rooms()->start();
    ASSERT_TRUE(process) << process.error();
    auto engine = Engine::load(find_engine_directory().value(), {m_catalog->preset_text()});
    ASSERT_TRUE(engine) << engine.error();

    auto sound = make_noise(BLOCK_FRAMES * 60);
    for (std::size_t room = 1; room < ROOM_COUNT; ++room)
    {
        auto slot = m_slots[room - 1];
        SCOPED_TRACE(m_catalog->label(slot));

        ASSERT_TRUE(process.value()->reset(m_catalog->rooms()->rooms()[room], DEFAULT_SEED));
        LowRates rates{};
        auto     expected = sound;
        for (std::size_t i{}; i < sound.size(); i += BLOCK_FRAMES)
        {
            Block block{};
            Block khz22{};
            std::copy_n(expected.begin() + (std::ptrdiff_t)i, BLOCK_FRAMES, block.begin());

            std::array<StereoSample, LowRates::KHZ11_FRAMES> khz11{};
            auto                                             frames = std::span{khz22}.first<LowRates::KHZ22_FRAMES>();
            rates.lower(block, khz11, frames);
            ASSERT_TRUE(process.value()->process(frames));
            rates.raise(*engine.value(), khz22, SoundRate::Khz22);
            std::ranges::copy(khz22, expected.begin() + (std::ptrdiff_t)i);
        }

        EXPECT_EQ(count_differences(*m_effect, slot, sound, expected), 0u);
    }
}

// The dry sound waits for this long, so a wrong number would make the two cancel each other out.
TEST_F(RoomTest, IsAsLateAsItSays)
{
    // This one only has an echo that comes much later.
    EffectSettings settings{.preset = slot_of("Outside Small")};
    ASSERT_NE(settings.preset, 0u);

    constexpr std::size_t FRAME_COUNT = BLOCK_FRAMES * 12;
    constexpr std::size_t PULSE_FRAME = 1000;
    std::vector<float>    audio(FRAME_COUNT);
    for (std::size_t i{}; i < FRAME_COUNT; ++i)
    {
        constexpr auto PULSE_WIDTH = 20.0;
        auto           distance    = ((double)i - (double)PULSE_FRAME) / PULSE_WIDTH;
        audio[i]                   = (float)(0.5 * std::exp(-distance * distance));
    }

    auto right = audio;
    m_effect->prepare(ENGINE_SAMPLE_RATE, settings);
    m_effect->process({audio.data(), right.data()}, {audio.data(), right.data()}, FRAME_COUNT);

    auto delay = (std::ranges::max_element(audio) - audio.begin()) - (std::ptrdiff_t)PULSE_FRAME;
    EXPECT_NEAR((double)delay, (double)(m_effect->latency() + m_effect->preset_delay()), 1.0);
    EXPECT_GT(m_effect->preset_delay(), 0);

    m_effect->prepare(ENGINE_SAMPLE_RATE, {});
    EXPECT_EQ(m_effect->preset_delay(), 0);
}

// The helpers take a moment to start, and a host can stop and start again before they're there.
TEST_F(RoomTest, StartsAfterAnEarlyStop)
{
    auto silence = make_silence(BLOCK_FRAMES);
    m_effect->prepare(ENGINE_SAMPLE_RATE, {});
    m_effect->set({.preset = m_slots.front()});
    run(*m_effect, silence);
    m_effect->clear();

    bool is_playing{};
    for (std::size_t i{}; i < 500 && !is_playing; ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds{20});
        run(*m_effect, silence);
        is_playing = m_effect->preset_delay() > 0;
    }

    EXPECT_TRUE(is_playing);
}

TEST_F(RoomTest, ChangesRoomsWithoutClicks)
{
    // Offline, every room starts right away instead of when its helper is there.
    m_effect->prepare(ENGINE_SAMPLE_RATE, {}, true);

    auto slots = m_slots;
    slots.emplace_back(0);

    auto audio = play_sine(*m_effect, slots.size(), BLOCK_FRAMES * 12, 200.0, [&](std::size_t i) { m_effect->set({.preset = slots[i]}); });

    // The tunnels distort loud bass, which makes steps of 0.08 by itself. A click would jump by about as much as the whole wave.
    EXPECT_GT(largest_step(audio), 0.0f);
    EXPECT_LT(largest_step(audio), 0.1f);
}

// Part of the dry sound stays when a sound has a position, and it's late while a room plays. It used to jump there and back.
TEST_F(RoomTest, ChangesRoomsWithoutClicksWhenPlaced)
{
    auto settings = [](std::size_t slot) noexcept { return EffectSettings{.preset = slot, .position = SoundPosition{.distance = 120.0f}}; };
    m_effect->prepare(ENGINE_SAMPLE_RATE, settings(0), true);

    auto change = [&](std::size_t i) { m_effect->set(settings(i % 2 == 0 ? 0 : m_slots[i / 2])); };
    auto audio  = play_sine(*m_effect, m_slots.size() * 2, BLOCK_FRAMES * 12, 200.0, change);
    EXPECT_GT(largest_step(audio), 0.0f);
    EXPECT_LT(largest_step(audio), 0.1f);
}

// The dry sound is late right away then, instead of fading from where it was before the stop.
TEST_F(RoomTest, StartsPlacedAfterAStop)
{
    EffectSettings preset{.position = SoundPosition{.distance = 120.0f}};
    EffectSettings room{.preset = m_slots[0], .position = SoundPosition{.distance = 120.0f}};
    auto           play = [&] { return play_sine(*m_effect, 20, BLOCK_FRAMES, 200.0, [](std::size_t) {}); };
    for (auto &&[before, after] : {std::pair{preset, room}, std::pair{room, preset}})
    {
        // Playing it once first makes sure that nothing is left from other settings.
        m_effect->prepare(ENGINE_SAMPLE_RATE, after, true);
        play();
        m_effect->clear();
        auto expected = play();

        m_effect->prepare(ENGINE_SAMPLE_RATE, before, true);
        play();
        m_effect->set(after);
        m_effect->clear();
        EXPECT_TRUE(play() == expected) << after.preset;
    }
}

// Every change makes a new room, which has no sound in it yet. We found that this cut off the old one's tail.
TEST_F(RoomTest, KeepsItsTailWhenAKnobMoves)
{
    EXPECT_GT(count_kept_tails(*m_effect, m_slots), 0u);
}

// We found that moving a knob cut off the echoes of everything that played more than two seconds ago.
TEST_F(RoomTest, KeepsOldEchoesWhenAKnobMoves)
{
    EXPECT_GT(count_kept_echoes(*m_effect, m_slots), 0u);
}

TEST_F(RoomTest, KeepsPlayingWhenAHelperCrashes)
{
    // Its echoes are still there long after the sound stops.
    EffectSettings settings{.preset = slot_of("Outside Large")};
    ASSERT_NE(settings.preset, 0u);

    auto play = [&](float level)
    {
        constexpr std::size_t FRAME_COUNT = BLOCK_FRAMES * 4;
        std::vector<float>    audio(FRAME_COUNT);
        for (std::size_t i{}; i < FRAME_COUNT; ++i)
        {
            audio[i] = level * (float)std::sin((double)i * 0.05);
        }

        auto right = audio;
        m_effect->process({audio.data(), right.data()}, {audio.data(), right.data()}, FRAME_COUNT);

        return std::abs(*std::ranges::max_element(audio, {}, [](float sample) { return std::abs(sample); }));
    };

    constexpr std::size_t PART_COUNT = 20;
    auto                  has_echo   = [&]
    {
        for (std::size_t i{}; i < PART_COUNT; ++i)
        {
            play(0.25f);
        }

        // Let the sound itself get through first.
        for (std::size_t i{}; i < 2; ++i)
        {
            play(0.0f);
        }

        float loudest{};
        for (std::size_t i{}; i < PART_COUNT; ++i)
        {
            loudest = std::max(loudest, play(0.0f));
        }

        return loudest > 0.01f;
    };

    m_effect->prepare(ENGINE_SAMPLE_RATE, settings);
    EXPECT_TRUE(has_echo());

    ASSERT_GE(end_helpers(), 2u);

    // Without its helper, the sound goes through unchanged instead of stopping.
    play(0.25f);
    EXPECT_NEAR(play(0.25f), 0.25f, 0.02f);

    bool is_back{};
    for (std::size_t i{}; i < 200 && !is_back; ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds{50});
        is_back = has_echo();
    }

    EXPECT_TRUE(is_back);

    // It gives up when the helpers keep crashing, and the sound still goes through.
    for (std::size_t i{}; i < 4; ++i)
    {
        end_helpers();
        for (std::size_t j{}; j < 10; ++j)
        {
            play(0.25f);
            std::this_thread::sleep_for(std::chrono::milliseconds{20});
        }
    }

    EXPECT_EQ(end_helpers(), 0u);
    EXPECT_FALSE(has_echo());
    EXPECT_NEAR(play(0.25f), 0.25f, 0.02f);

    // We found that the preset before a room that can't start kept playing.
    auto metallic = std::ranges::find(KNOWN_PRESETS, "Metallic Small", &KnownPreset::name);
    ASSERT_NE(metallic, KNOWN_PRESETS.end());

    settings.preset = (std::size_t)(metallic - KNOWN_PRESETS.begin());
    m_effect->set(settings);
    EXPECT_TRUE(has_echo());

    settings.preset = slot_of("Outside Large");
    m_effect->set(settings);

    bool is_stopped{};
    for (std::size_t i{}; i < 20 && !is_stopped; ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds{50});
        is_stopped = !has_echo();
    }

    ASSERT_TRUE(is_stopped);

    // We also found that exporting waited for that room forever.
    m_effect->prepare(ENGINE_SAMPLE_RATE, settings, true);
    EXPECT_FALSE(has_echo());

    auto values              = (*m_catalog)[settings.preset].effects.values;
    values.processors[0][0] += 0.01f;
    settings.preset_values   = values;
    m_effect->set(settings);
    EXPECT_FALSE(has_echo());
    EXPECT_NEAR(play(0.25f), 0.25f, 0.02f);
}

TEST_F(RoomTest, AddsEffectsThatARoomDoesNotUse)
{
    PresetChecker checker{};
    auto          sound = make_noise(BLOCK_FRAMES * 40);
    for (auto &&slot : m_slots)
    {
        SCOPED_TRACE(m_catalog->label(slot));

        auto &preset = (*m_catalog)[slot];
        auto  play   = [&](const PresetValues &values)
        {
            auto process = m_catalog->rooms()->start();
            auto played  = sound;
            EXPECT_TRUE(process && try_room(*process.value(), to_room_values(preset.effects.with(values)), played));

            return played;
        };
        auto original = play(preset.effects.values);
        for (auto &&addition : *preset.effects.additions)
        {
            SCOPED_TRACE(effect_name(addition.type));

            auto changed = preset.effects;
            if (!changed.add(addition.type))
            {
                // A room can only have one of each.
                EXPECT_TRUE(std::ranges::contains(preset.effects.types, addition.type));

                continue;
            }

            auto &values = changed.values;
            EXPECT_EQ(clean_values(preset.effects, values), values);
            EXPECT_EQ(checker.check(*m_catalog, slot, values), PresetCheck::Works);
            EXPECT_FALSE(std::ranges::equal(play(values), original, {}, &StereoSample::left, &StereoSample::left));
        }
    }
}

TEST_F(RoomTest, SurvivesTheHighestAndLowestValues)
{
    PresetChecker checker{};
    for (auto &&slot : m_slots)
    {
        SCOPED_TRACE(m_catalog->label(slot));

        // With every effect, even the ones that the room doesn't use.
        auto &preset  = (*m_catalog)[slot].effects;
        auto  effects = preset;
        for (auto &&addition : *preset.additions)
        {
            effects.add(addition.type);
        }

        for (auto &&is_highest : {false, true})
        {
            auto values = effects.values;
            for (std::size_t i{}; i < effects.types.size(); ++i)
            {
                for (auto &&knob : find_knobs(effects.types[i], effects.values.processors[i]))
                {
                    values.processors[i][knob.value] = is_highest ? knob.maximum : knob.minimum;
                }
            }

            EXPECT_EQ(clean_values(preset, values), values);
            EXPECT_EQ(checker.check(*m_catalog, slot, values), PresetCheck::Works);
        }
    }
}

TEST_F(RoomTest, RejectsDamagedFiles)
{
    auto file = read_file(find_steam_app(HALF_LIFE_APP_ID).value() / "hw.dll");
    ASSERT_TRUE(file) << file.error();
    EXPECT_TRUE(find_room_code(file.value()));
    EXPECT_FALSE(find_room_code(""));
    EXPECT_FALSE(find_room_code("MZ"));
    for (std::size_t i{}; i < 16; ++i)
    {
        EXPECT_FALSE(find_room_code(std::string_view{file.value()}.substr(0, file->size() * i / 16))) << i;
    }
}

// We found that an unused copy of a console variable's name could lose every room.
TEST_F(RoomTest, IgnoresOtherCopiesOfAName)
{
    auto file = read_file(find_steam_app(HALF_LIFE_APP_ID).value() / "hw.dll");
    ASSERT_TRUE(file) << file.error();
    auto expected = find_room_code(file.value());
    ASSERT_TRUE(expected) << expected.error();

    auto numbers = [](auto &&code) noexcept
    { return std::bit_cast<std::array<std::uint32_t, sizeof(GoldSrcAddresses) / sizeof(std::uint32_t)>>(code.addresses); };
    for (auto &&name : {"room_type", ROOM_VALUE_NAMES[0]})
    {
        // Put a copy that nothing uses into the closest empty space before the real one.
        auto text = '\0' + std::string{name} + '\0';
        auto real = file->find(text);
        ASSERT_NE(real, std::string::npos) << name;
        auto place = file->rfind(std::string(text.size(), '\0'), real - text.size());
        ASSERT_NE(place, std::string::npos) << name;
        auto changed = file.value();
        changed.replace(place, text.size(), text);

        auto code = find_room_code(changed);
        ASSERT_TRUE(code) << name << ": " << code.error();
        EXPECT_EQ(numbers(code.value()), numbers(expected.value())) << name;
        EXPECT_EQ(code->rooms, expected->rooms) << name;
    }
}
