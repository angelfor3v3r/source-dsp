// What several test files use.

#pragma once

#include "effect/catalog.hpp"
#include "effect/effect.hpp"
#include "effect/preset_values.hpp"
#include "engine/engine.hpp"
#include "engine/steam.hpp"
#include "utility.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <numbers>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace source_dsp
{

using StereoAudio = std::array<std::vector<float>, 2>;

// One sample of a full scale sine wave at 44.1 kHz.
inline auto sine_at(std::size_t frame, double hertz) noexcept
{
    return (float)std::sin((double)frame * 2.0 * std::numbers::pi * hertz / 44100.0);
}

inline auto make_silence(std::size_t frame_count) noexcept
{
    return StereoAudio{std::vector<float>(frame_count), std::vector<float>(frame_count)};
}

// A sine on both sides for `sound_frames`, and then silence up to `frame_count`.
inline auto make_tone(std::size_t frame_count, std::size_t sound_frames, float level, double hertz) noexcept
{
    auto audio = make_silence(frame_count);
    for (std::size_t i{}; i < sound_frames; ++i)
    {
        audio[0][i] = audio[1][i] = level * sine_at(i, hertz);
    }

    return audio;
}

// Uses uneven block sizes, like hosts do around automation.
inline auto run(Effect &effect, const StereoAudio &input)
{
    StereoAudio output{std::vector<float>(input[0].size()), std::vector<float>(input[1].size())};
    std::size_t position{};
    for (std::size_t i{}; position < input[0].size(); ++i)
    {
        auto count = std::min(1 + i * 397 % 1500, input[0].size() - position);
        effect.process({input[0].data() + position, input[1].data() + position}, {output[0].data() + position, output[1].data() + position}, count);
        position += count;
    }

    return output;
}

// Plays a sine at a quarter of full scale in parts, and calls `change` with the number of each part before it. Returns the left side.
template <class Change>
auto play_sine(Effect &effect, std::size_t part_count, std::size_t part_frames, double hertz, Change change)
{
    auto               input = make_silence(part_frames);
    std::vector<float> output{};
    for (std::size_t i{}; i < part_count; ++i)
    {
        for (std::size_t j{}; j < part_frames; ++j)
        {
            input[0][j] = input[1][j] = 0.25f * sine_at(i * part_frames + j, hertz);
        }

        change(i);
        output.append_range(run(effect, input)[0]);
    }

    return output;
}

// Returns the largest step between two samples. A click is a step much larger than the ones that a sine makes by itself.
inline auto largest_step(std::span<const float> audio) noexcept
{
    float previous{};
    float largest{};
    for (auto &&sample : audio)
    {
        largest = std::max(largest, std::abs(sample - std::exchange(previous, sample)));
    }

    return largest;
}

// Noise that's quiet enough for any preset, and then silence to hear the tail.
inline auto make_noise(std::size_t frame_count)
{
    Random                    random{};
    std::vector<StereoSample> noise(frame_count);
    for (auto &&frame : std::span{noise}.first(frame_count / 2))
    {
        constexpr std::int32_t LEVEL = 8000;
        frame                        = make_noise_frame(random, LEVEL);
    }

    return noise;
}

// Plays `sound` through a preset, and returns how many samples aren't exactly what the game makes of it.
inline auto count_differences(Effect &effect, std::size_t slot, std::span<const StereoSample> sound, std::span<const StereoSample> game_sound)
{
    StereoAudio input{};
    for (auto &&frame : sound)
    {
        input[0].emplace_back((float)frame.left / SAMPLE_SCALE);
        input[1].emplace_back((float)frame.right / SAMPLE_SCALE);
    }

    effect.prepare(ENGINE_SAMPLE_RATE, {.preset = slot});

    auto output  = run(effect, input);
    auto latency = (std::size_t)effect.latency();
    EXPECT_LT(latency, sound.size());

    std::size_t differences{};
    for (std::size_t i{}; i + latency < sound.size(); ++i)
    {
        differences += output[0][i + latency] == (float)game_sound[i].left / SAMPLE_SCALE ? 0 : 1;
        differences += output[1][i + latency] == (float)game_sound[i].right / SAMPLE_SCALE ? 0 : 1;
    }

    return differences;
}

// Plays half a second of noise and then silence, with a change of settings after `wait_frames` of it. Returns how loud the tail is after the change
// is over.
inline auto tail_level(Effect &effect, const EffectSettings &before, const EffectSettings &after, std::size_t wait_frames = 0)
{
    constexpr std::size_t PART_FRAMES = 22050;

    // Offline, a change waits for its chain, so it always happens at the same time.
    effect.prepare(ENGINE_SAMPLE_RATE, before, true);

    Random random{};
    auto   silence = make_silence(PART_FRAMES);
    auto   noise   = silence;
    for (auto &&sample : noise[0])
    {
        sample = (float)random.next(-8000, 8000) / SAMPLE_SCALE;
    }

    noise[1] = noise[0];
    run(effect, noise);
    run(effect, make_silence(wait_frames));
    effect.set(after);

    auto  output = run(effect, silence);
    float energy{};
    for (auto &&sample : std::span{output[0]}.subspan(PART_FRAMES / 2))
    {
        energy += sample * sample;
    }

    return std::sqrt(energy / ((float)PART_FRAMES / 2.0f));
}

// Moves one knob of every preset a tiny bit while its tail plays, and expects the tail to go on. Returns how many of them have a tail that long.
inline auto count_kept_tails(Effect &effect, std::span<const std::size_t> slots)
{
    std::size_t count{};
    for (auto &&slot : slots)
    {
        SCOPED_TRACE(effect.catalog().label(slot));

        auto &effects  = effect.catalog()[slot].effects;
        auto  values   = effects.values;
        auto  knobs    = find_knobs(effects.types[0], values.processors[0]);
        auto  can_move = [&](auto &&knob) { return knob.choices.empty() && values.processors[0][knob.value] != 0.0f; };
        auto  knob     = std::ranges::find_if(knobs, can_move);
        auto  expected = tail_level(effect, {.preset = slot}, {.preset = slot});
        if (knob == knobs.end() || expected < 0.001f)
        {
            continue;
        }

        values.processors[0][knob->value] *= 0.99f;

        auto level = tail_level(effect, {.preset = slot}, {.preset = slot, .preset_values = values});
        EXPECT_GT(level, expected * 0.5f) << knob->name;
        EXPECT_LT(level, expected * 2.0f) << knob->name;
        ++count;
    }

    return count;
}

// Makes a delay echo for a long time.
inline void lengthen_delay(ProcessorType type, ProcessorValues &delay)
{
    for (auto &&knob : find_knobs(type, delay))
    {
        if (knob.name == "Time")
        {
            delay[knob.value] = 600.0f;
        }
        else if (knob.name == "Feedback")
        {
            delay[knob.value] = 0.9f;
        }
    }
}

// Adds a long delay to every preset that has room for one, lets it echo for a few seconds and then moves a knob of the first effect. The echoes have
// to go on after that. Returns how many presets it tried.
inline auto count_kept_echoes(Effect &effect, std::span<const std::size_t> slots)
{
    std::size_t count{};
    for (auto &&slot : slots)
    {
        SCOPED_TRACE(effect.catalog().label(slot));

        auto &effects    = effect.catalog()[slot].effects;
        auto  with_delay = effects;
        auto  type       = ProcessorType::None;
        for (auto &&addition : *effects.additions)
        {
            if (effect_name(addition.type) == "Delay")
            {
                type = addition.type;
            }
        }

        auto place = with_delay.add(type);
        if (!place)
        {
            continue;
        }

        auto  before                = effects.values;
        auto &delay                 = before.processors[place.value()];
        before.added[place.value()] = type;
        delay                       = with_delay.values.processors[place.value()];
        lengthen_delay(type, delay);

        before     = clean_values(effects, before);
        auto after = before;
        auto knobs = find_knobs(effects.types[0], after.processors[0]);
        auto knob  = std::ranges::find_if(knobs, [&](auto &&value) { return value.choices.empty() && after.processors[0][value.value] != 0.0f; });
        if (knob == knobs.end())
        {
            continue;
        }

        after.processors[0][knob->value] *= 0.99f;

        constexpr std::size_t WAIT_FRAMES = 5 * 44100;
        auto expected = tail_level(effect, {.preset = slot, .preset_values = before}, {.preset = slot, .preset_values = before}, WAIT_FRAMES);
        if (expected < 0.001f)
        {
            continue;
        }

        auto level = tail_level(effect, {.preset = slot, .preset_values = before}, {.preset = slot, .preset_values = after}, WAIT_FRAMES);
        EXPECT_GT(level, expected * 0.5f) << knob->name;
        EXPECT_LT(level, expected * 2.0f) << knob->name;
        ++count;
    }

    return count;
}

// Only true if the game really isn't installed. Tests fail if it is but can't be read.
inline auto is_missing(std::uint32_t app_id)
{
    auto folder = find_steam_app(app_id);

    return !folder && folder.error().is_missing;
}

// Returns why nothing can run, if it's only because there's no game with Source's engine. Tests skip then. If there is one but it doesn't work, they
// have to fail, since that's how we find out that an update broke the plugin.
inline std::string find_missing_base()
{
    auto directory = find_engine_directory();

    return !directory && directory.error().is_missing ? directory.error().message : "";
}

// For the presets that run in another game's code, so these skip without the game.
class GamePresetTest : public testing::Test
{
protected:
    // Loads `m_effect` and fills `m_slots` with the presets that `is_wanted` returns true for. Only call this from `SetUp`, since a skip in here
    // doesn't stop a test that's already running.
    template <class Predicate>
    void find_slots(std::uint32_t app_id, std::string_view game, Predicate is_wanted)
    {
        if (is_missing(app_id))
        {
            GTEST_SKIP() << game << " isn't installed.";
        }

        auto missing = find_missing_base();
        if (!missing.empty())
        {
            GTEST_SKIP() << missing;
        }

        m_catalog = Catalog::shared();
        ASSERT_EQ(m_catalog->error(), "");

        for (std::size_t i{}; i < PRESET_SLOT_COUNT; ++i)
        {
            if (is_wanted((*m_catalog)[i]))
            {
                m_slots.emplace_back(i);
            }
        }

        ASSERT_FALSE(m_slots.empty()) << m_catalog->game_message();

        auto effect = Effect::load();
        ASSERT_TRUE(effect) << effect.error();
        m_effect = std::move(effect.value());
    }

    // Returns the first of them that `is_wanted` returns true for. Without one, the test fails and this returns 0.
    template <class Predicate>
    std::size_t find_slot(Predicate is_wanted) const
    {
        auto slot = std::ranges::find_if(m_slots, [&](std::size_t i) { return is_wanted((*m_catalog)[i]); });

        if (slot == m_slots.end())
        {
            ADD_FAILURE() << "None of the presets is the wanted one.";

            return 0;
        }

        return *slot;
    }

    std::unique_ptr<Effect>  m_effect{};
    std::shared_ptr<Catalog> m_catalog{};
    std::vector<std::size_t> m_slots{};
};

} // namespace source_dsp
