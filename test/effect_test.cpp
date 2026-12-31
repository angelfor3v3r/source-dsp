// These run the real engine, so they skip if neither Team Fortress 2 nor the Source SDK is installed.

#include "effect/block.hpp"
#include "effect/catalog.hpp"
#include "effect/delay.hpp"
#include "effect/effect.hpp"
#include "effect/effect_order.hpp"
#include "effect/fading_slot.hpp"
#include "effect/filter.hpp"
#include "effect/low_rates.hpp"
#include "effect/preset_values.hpp"
#include "effect/presets.hpp"
#include "effect/quality.hpp"
#include "effect/rack.hpp"
#include "effect/tremolo.hpp"
#include "effect/voice.hpp"
#include "engine/engine.hpp"
#include "engine/steam.hpp"
#include "engine/voice_codec.hpp"
#include "helpers.hpp"
#include "utility.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <format>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace source_dsp;

namespace
{

constexpr std::array SAMPLE_RATES{32000.0, 44100.0, 44101.0, 48000.0, 96000.0, 192000.0};

// Returns the loudest sample, ignoring its sign.
auto peak(std::span<const float> audio) noexcept
{
    float loudest{};
    for (auto &&sample : audio)
    {
        loudest = std::max(loudest, std::abs(sample));
    }

    return loudest;
}

// Returns the most that `loud` differs from `quiet` made `ratio` times louder.
auto largest_difference(std::span<const float> loud, std::span<const float> quiet, float ratio) noexcept
{
    float largest{};
    for (std::size_t i{}; i < loud.size(); ++i)
    {
        largest = std::max(largest, std::abs(loud[i] - quiet[i] * ratio));
    }

    return largest;
}

// A click bends a held sine much more sharply than the sine itself does.
auto sharpest_bend(std::span<const float> audio) noexcept
{
    float sharpest{};
    for (std::size_t i = 2; i < audio.size(); ++i)
    {
        sharpest = std::max(sharpest, std::abs(audio[i] - 2.0f * audio[i - 1] + audio[i - 2]));
    }

    return sharpest;
}

class EffectTest : public testing::Test
{
protected:
    void SetUp() override
    {
        auto missing = find_missing_base();
        if (!missing.empty())
        {
            GTEST_SKIP() << missing;
        }

        auto effect = Effect::load();
        ASSERT_TRUE(effect) << effect.error();
        m_effect = std::move(effect.value());
    }

    auto run(const StereoAudio &input) { return source_dsp::run(*m_effect, input); }

    // Returns the loudest sample within 5 ms of a time after the latency.
    auto level_at(const std::vector<float> &audio, double sample_rate, double milliseconds) const noexcept
    {
        auto center = (std::ptrdiff_t)(milliseconds * sample_rate / 1000.0) + m_effect->latency();
        auto margin = (std::ptrdiff_t)(sample_rate * 0.005);
        auto begin  = audio.begin() + std::max<std::ptrdiff_t>(center - margin, 0);

        return peak({begin, audio.begin() + center + margin});
    }

    std::unique_ptr<Effect> m_effect{};
};

// Without a preset or delay, the engine passes sound through, so the output must be the input, late by exactly the reported latency.
TEST_F(EffectTest, ReportsExactLatency)
{
    for (auto &&sample_rate : SAMPLE_RATES)
    {
        m_effect->prepare(sample_rate, {});

        // The timing of blocks against host samples takes up to 5.12 seconds to repeat, at 32 kHz. Only 44101 Hz takes longer than this.
        auto length = (std::size_t)sample_rate * 6;
        auto input  = make_silence(length);
        for (std::size_t i{}; i < input[0].size(); ++i)
        {
            input[0][i] = 0.5f * (float)std::sin((double)i * 2.0 * std::numbers::pi * 440.0 / sample_rate);
            input[1][i] = -input[0][i];
        }

        auto  output = run(input);
        auto  delay  = (std::size_t)m_effect->latency();
        float largest_error{};

        // Leaves out the edges, where the resampler rings.
        for (std::size_t i = 4000; i + delay + 4000 < output[0].size(); ++i)
        {
            largest_error = std::max(largest_error, std::abs(output[0][i + delay] - input[0][i]));
            largest_error = std::max(largest_error, std::abs(output[1][i + delay] - input[1][i]));
        }

        std::printf("%.0f Hz has %d samples of latency, error %f\n", sample_rate, m_effect->latency(), (double)largest_error);
        EXPECT_LT(largest_error, 0.001f) << sample_rate;
    }
}

TEST_F(EffectTest, PlacesEchoes)
{
    for (auto &&sample_rate : SAMPLE_RATES)
    {
        auto input = make_silence((std::size_t)sample_rate * 3);

        // A short burst, so the resampler keeps most of it.
        std::fill_n(input[0].begin() + 100, (std::size_t)(sample_rate * 0.002), 0.5f);
        std::ranges::copy(input[0], input[1].begin());

        m_effect->prepare(
            sample_rate,
            {.preset = 0, .delay = {.mode = DelayMode::Standard, .time_milliseconds = 300.0f, .feedback = 0.5f, .filter = DelayFilter::Off}}
        );

        // Lets the delay fade in first.
        run(make_silence((std::size_t)sample_rate));
        auto standard = run(input);
        for (auto &&channel : standard)
        {
            EXPECT_LT(level_at(channel, sample_rate, 0.0), 0.01f) << sample_rate;
            EXPECT_NEAR(level_at(channel, sample_rate, 300.0), 0.5f, 0.1f) << sample_rate;
            EXPECT_NEAR(level_at(channel, sample_rate, 600.0), 0.25f, 0.06f) << sample_rate;
        }

        for (auto &&pan : {-1.0f, 1.0f})
        {
            m_effect->prepare(
                sample_rate,
                {.preset = 0,
                 .delay  = {
                     .mode              = DelayMode::PingPong,
                     .time_milliseconds = 300.0f,
                     .feedback          = 0.5f,
                     .filter            = DelayFilter::Off,
                     .tone_hertz        = 8000.0f,
                     .pan               = pan
                 }}
            );
            run(make_silence((std::size_t)sample_rate));
            auto  ping_pong = run(input);
            auto &first     = ping_pong[pan > 0.0f ? 1 : 0];
            auto &second    = ping_pong[pan > 0.0f ? 0 : 1];
            EXPECT_NEAR(level_at(first, sample_rate, 300.0), 0.5f, 0.1f) << sample_rate;
            EXPECT_LT(level_at(second, sample_rate, 300.0), 0.01f) << sample_rate;
            EXPECT_LT(level_at(first, sample_rate, 600.0), 0.01f) << sample_rate;
            EXPECT_NEAR(level_at(second, sample_rate, 600.0), 0.25f, 0.06f) << sample_rate;
            EXPECT_NEAR(level_at(first, sample_rate, 900.0), 0.125f, 0.04f) << sample_rate;
        }
    }
}

// Standard echoes all land at the pan, and ping-pong echoes land at the pan and its mirror image in turns.
TEST_F(EffectTest, PansEchoes)
{
    constexpr auto SAMPLE_RATE = 44100.0;
    auto           echoes      = [&](DelayMode mode, float pan, float left, float right)
    {
        auto input = make_silence(SAMPLE_RATE * 2);
        std::fill_n(input[0].begin() + 100, 88, left);
        std::fill_n(input[1].begin() + 100, 88, right);

        m_effect->prepare(
            SAMPLE_RATE,
            {.preset = 0,
             .delay  = {.mode = mode, .time_milliseconds = 300.0f, .feedback = 0.5f, .filter = DelayFilter::Off, .tone_hertz = 8000.0f, .pan = pan}}
        );
        run(make_silence(SAMPLE_RATE));
        auto output = run(input);

        // Left and right of the first echo, then of the second.
        return std::array{
            level_at(output[0], SAMPLE_RATE, 300.0),
            level_at(output[1], SAMPLE_RATE, 300.0),
            level_at(output[0], SAMPLE_RATE, 600.0),
            level_at(output[1], SAMPLE_RATE, 600.0),
        };
    };

    for (auto &&pan : {-1.0f, -0.3f, 0.0f, 0.3f, 1.0f})
    {
        auto standard = echoes(DelayMode::Standard, pan, 0.5f, 0.5f);
        EXPECT_NEAR(std::hypot(standard[0], standard[1]), 0.5f * std::sqrt(2.0f), 0.05f) << pan;
        EXPECT_NEAR(standard[2], standard[0] / 2.0f, 0.02f) << pan;
        EXPECT_NEAR(standard[3], standard[1] / 2.0f, 0.02f) << pan;
        EXPECT_EQ(standard[1] > standard[0] + 0.05f, pan > 0.0f) << pan;
        EXPECT_EQ(standard[0] > standard[1] + 0.05f, pan < 0.0f) << pan;

        auto ping_pong = echoes(DelayMode::PingPong, pan, 0.5f, 0.5f);
        EXPECT_NEAR(std::hypot(ping_pong[0], ping_pong[1]), 0.5f, 0.05f) << pan;
        EXPECT_NEAR(ping_pong[2], ping_pong[1] / 2.0f, 0.02f) << pan;
        EXPECT_NEAR(ping_pong[3], ping_pong[0] / 2.0f, 0.02f) << pan;
        EXPECT_EQ(ping_pong[1] > ping_pong[0] + 0.05f, pan > 0.0f) << pan;
        EXPECT_EQ(ping_pong[0] > ping_pong[1] + 0.05f, pan < 0.0f) << pan;
    }

    // A sound that's only on the left still echoes when the pan is all the way right.
    auto moved = echoes(DelayMode::Standard, 1.0f, 0.5f, 0.0f);
    EXPECT_LT(moved[0], 0.01f);
    EXPECT_NEAR(moved[1], 0.354f, 0.05f);
}

// Sends a sine burst through each filter and checks the first two echoes, since each pass has to filter again.
TEST_F(EffectTest, FiltersEveryEcho)
{
    struct Case
    {
        DelayFilter filter{};
        double      frequency{};
        float       first{};
        float       second{};
    };

    // The engine's lowpass and highpass are at half level at the cutoff, and two octaves further, they are at about 0.06.
    constexpr auto CASES = std::to_array<Case>({
        {.filter = DelayFilter::Off, .frequency = 1000.0, .first = 0.5f, .second = 0.25f},
        {.filter = DelayFilter::Lowpass, .frequency = 1000.0, .first = 0.25f, .second = 0.0625f},
        {.filter = DelayFilter::Lowpass, .frequency = 100.0, .first = 0.5f, .second = 0.25f},
        {.filter = DelayFilter::Lowpass, .frequency = 4000.0, .first = 0.03f, .second = 0.0f},
        {.filter = DelayFilter::Highpass, .frequency = 1000.0, .first = 0.25f, .second = 0.0625f},
        {.filter = DelayFilter::Highpass, .frequency = 8000.0, .first = 0.5f, .second = 0.25f},
        {.filter = DelayFilter::Highpass, .frequency = 250.0, .first = 0.03f, .second = 0.0f},
        {.filter = DelayFilter::Bandpass, .frequency = 1000.0, .first = 0.5f, .second = 0.25f},
        {.filter = DelayFilter::Bandpass, .frequency = 100.0, .first = 0.12f, .second = 0.015f},
        {.filter = DelayFilter::Bandpass, .frequency = 10000.0, .first = 0.11f, .second = 0.012f},
    });

    for (auto &&[filter, frequency, first, second] : CASES)
    {
        m_effect->prepare(
            44100.0,
            {.preset = 0,
             .delay  = {.mode = DelayMode::Standard, .time_milliseconds = 500.0f, .feedback = 0.5f, .filter = filter, .tone_hertz = 1000.0f}}
        );
        run(make_silence(44100));

        auto input = make_tone(66150, 8820, 0.5f, frequency);

        // Looks at the middle of each echo.
        auto echoes = run(input)[0];
        EXPECT_NEAR(level_at(echoes, 44100.0, 600.0), first, 0.05f) << (std::int32_t)filter << " at " << frequency;
        EXPECT_NEAR(level_at(echoes, 44100.0, 1100.0), second, 0.04f) << (std::int32_t)filter << " at " << frequency;
    }
}

// At a tenth of the sample rate, each value lasts 10 samples, and 4 bits leave steps of an eighth.
TEST_F(EffectTest, ReducesSampleRateAndBits)
{
    m_effect->prepare(
        44100.0,
        {.preset = 0,
         .delay  = {
             .mode              = DelayMode::Standard,
             .time_milliseconds = 500.0f,
             .feedback          = 0.5f,
             .filter            = DelayFilter::Off,
             .tone_hertz        = 8000.0f,
             .pan               = 0.0f,
             .sample_rate       = 4410.0f,
             .bits              = 4
         }}
    );
    run(make_silence(44100));

    auto input = make_silence(44100);
    for (std::size_t i{}; i < input[0].size(); ++i)
    {
        input[0][i] = 0.7f * sine_at(i, 440.0);
    }

    auto        echo = run(input)[0];
    std::size_t change_count{};
    for (std::size_t i = 30000; i < 40000; ++i)
    {
        EXPECT_EQ(echo[i] * 8.0f, std::round(echo[i] * 8.0f));
        change_count += echo[i] != echo[i - 1] ? 1 : 0;
    }

    EXPECT_GT(change_count, 700);
    EXPECT_LE(change_count, 1000);
}

// 16 steps at 30 BPM, far past the engine's own limit of a second.
TEST_F(EffectTest, DelaysForManySeconds)
{
    m_effect->prepare(
        44100.0, {.preset = 0, .delay = {.mode = DelayMode::Standard, .time_milliseconds = 8000.0f, .feedback = 0.5f, .filter = DelayFilter::Off}}
    );
    run(make_silence(44100));

    auto input = make_silence(44100 * 9);
    std::fill_n(input[0].begin() + 100, 200, 0.5f);
    auto echoes = run(input)[0];
    EXPECT_NEAR(level_at(echoes, 44100.0, 8000.0), 0.5f, 0.1f);
    std::fill(echoes.end() - 44100 - 2000, echoes.end(), 0.0f);
    EXPECT_LT(peak(echoes), 0.001f);
}

// Changes everything at once while a sine plays.
TEST_F(EffectTest, ChangesDelayWithoutClicks)
{
    m_effect->prepare(44100.0, {.preset = 0, .delay = {.mode = DelayMode::Standard, .time_milliseconds = 300.0f, .feedback = 0.5f}});

    auto change = [&](std::size_t i) noexcept
    {
        m_effect->set(
            {.preset = 0,
             .delay  = {
                 .mode              = i % 3 == 0 ? DelayMode::Standard : DelayMode::PingPong,
                 .time_milliseconds = 100.0f + (float)(i * 37 % 400),
                 .feedback          = 0.5f,
                 .filter            = (DelayFilter)(i / 5 % 4),
                 .tone_hertz        = 2000.0f,
                 .pan               = (float)(i % 5) * 0.5f - 1.0f
             }}
        );
    };

    constexpr auto SINE_STEP = 0.25 * 2.0 * std::numbers::pi * 200.0 / 44100.0;

    // Overlapping echoes add up to at most twice the sine.
    EXPECT_LT(largest_step(play_sine(*m_effect, 200, 3000, 200.0, change)), SINE_STEP * 3.0);
}

// The engine's own fade jumps, so switching presets used to click.
TEST_F(EffectTest, ChangesPresetsWithoutClicks)
{
    // `Explosion Ring` plays the sine at a quarter of its level, so a jump would be easy to see.
    auto ring = (std::size_t)(std::ranges::find(KNOWN_PRESETS, "Explosion Ring", &KnownPreset::name) - KNOWN_PRESETS.begin());
    ASSERT_LT(ring, KNOWN_PRESETS.size());
    m_effect->prepare(44100.0, {});

    auto change = [&](std::size_t i) noexcept { m_effect->set({.preset = i % 2 == 0 ? ring : 0, .delay = {}}); };

    constexpr auto SINE_STEP = 0.25 * 2.0 * std::numbers::pi * 200.0 / 44100.0;
    EXPECT_LT(largest_step(play_sine(*m_effect, 40, 5000, 200.0, change)), SINE_STEP * 1.5);
}

// The delay used to keep its old sound while it was off and play it when turned back on.
TEST_F(EffectTest, ForgetsEchoesWhenDelayIsOff)
{
    EffectSettings on{.preset = 0, .delay = {.mode = DelayMode::Standard, .time_milliseconds = 500.0f, .feedback = 0.9f}};
    m_effect->prepare(44100.0, on);

    auto silence = make_silence(44100);
    auto input   = silence;

    // Plays until the end, so the delay is switched off in the middle of an echo.
    std::ranges::fill(input[0], 0.5f);
    input[1] = input[0];
    run(input);

    m_effect->set({});
    run(silence);

    m_effect->set(on);
    for (auto &&channel : run(silence))
    {
        EXPECT_LT(peak(channel), 0.001f);
    }
}

// The menu should have no copies, and no presets that do nothing.
TEST_F(EffectTest, EveryPresetSoundsDifferent)
{
    auto   input = make_silence(44100);
    Random random{};
    for (std::size_t i{}; i < input[0].size() / 2; ++i)
    {
        input[0][i] = random.next(-0.9f, 0.9f);
        input[1][i] = random.next(-0.9f, 0.9f);
    }

    auto                    &catalog = m_effect->catalog();
    std::vector<StereoAudio> outputs{};
    std::vector<std::string> labels{};
    for (std::size_t i{}; i < PRESET_SLOT_COUNT; ++i)
    {
        if (!catalog[i].is_available || !catalog[i].is_listed)
        {
            continue;
        }

        m_effect->prepare(44100.0, {.preset = i, .delay = {}});
        outputs.emplace_back(run(input));
        labels.emplace_back(catalog.label(i));
        EXPECT_GT(peak(outputs.back()[0]), 0.001f) << labels.back();
        for (std::size_t j{}; j + 1 < outputs.size(); ++j)
        {
            EXPECT_NE(outputs.back(), outputs[j]) << labels.back() << " and " << labels[j];
        }
    }

    EXPECT_GT(outputs.size(), 1);
    std::printf("%zu presets, including `None`\n", outputs.size());
}

TEST_F(EffectTest, RackEffectsDoTheirJob)
{
    constexpr std::size_t SOUND_FRAMES = 66150;
    auto                  input        = make_tone(SOUND_FRAMES * 2, SOUND_FRAMES, 0.25f, 440.0);

    auto render = [&](const RackSettings &rack)
    {
        m_effect->prepare(44100.0, {.preset = 0, .delay = {}, .rack = rack});

        return run(input);
    };

    // The middle of the sound, after every effect has settled.
    auto middle = [](const std::vector<float> &audio) { return std::span{audio}.subspan(22050, 40000); };

    // How strong one note is.
    auto strength = [&](const std::vector<float> &audio, double hertz)
    {
        // Measures short pieces, so the jumps in phase between the pitch shifter's slices don't cancel out.
        constexpr std::size_t PIECE_FRAMES = 4410;

        double total{};
        auto   part = middle(audio);
        for (std::size_t i{}; i + PIECE_FRAMES <= part.size(); i += PIECE_FRAMES)
        {
            std::complex<double> sum{};
            for (std::size_t j{}; j < PIECE_FRAMES; ++j)
            {
                sum += (double)part[i + j] * std::polar(1.0, (double)j * -2.0 * std::numbers::pi * hertz / 44100.0);
            }

            total += std::abs(sum);
        }

        return total;
    };

    auto dry = render({});

    RackSettings distortion{.has_distortion = true, .drive_decibels = 24.0f, .distortion_mix = 1.0f};
    auto         distorted = render(distortion);

    // A clipped sine spends most of its time near its peak.
    auto high_samples = [&](const std::vector<float> &audio)
    {
        auto part = middle(audio);
        auto top  = peak(part) * 0.9f;

        return std::ranges::count_if(part, [&](float sample) { return std::abs(sample) > top; });
    };
    EXPECT_GT(high_samples(distorted[0]), high_samples(dry[0]) * 2);
    EXPECT_NEAR(peak(middle(distorted[0])), 0.25f, 0.05f);

    for (auto &&semitones : {-12.0f, 0.0f, 7.0f, 12.0f})
    {
        RackSettings pitch{.has_pitch = true, .semitones = semitones};
        auto         shifted = render(pitch)[0];
        auto         note    = 440.0 * std::exp2(semitones / 12.0f);

        // The engine's pitch shifter is up to about a semitone out of tune.
        for (auto &&wrong_note : {note * 0.8, note * 1.25})
        {
            EXPECT_GT(strength(shifted, note), strength(shifted, wrong_note) * 3.0) << semitones;
        }
    }

    RackSettings chorus{.has_chorus = true, .chorus_mix = 0.5f};
    auto         wide = render(chorus);
    EXPECT_NE(wide[0], wide[1]);

    RackSettings reverb{.has_reverb = true, .reverb_decay = 0.95f, .reverb_mix = 1.0f};

    auto tail = [](const std::vector<float> &audio) { return peak(std::span{audio}.subspan(SOUND_FRAMES + 8820, 4410)); };
    EXPECT_LT(tail(dry[0]), 0.001f);
    EXPECT_GT(tail(render(reverb)[0]), 0.05f);
}

// The engine turns its reverb down by up to 11 dB as the decay goes up, and mixes in so much of the input that the reverb is hard to hear.
TEST_F(EffectTest, ReverbKeepsItsLevel)
{
    constexpr std::size_t SOUND_FRAMES = 88200;
    auto                  noise        = make_silence(SOUND_FRAMES);
    auto                  click        = make_silence(SOUND_FRAMES);
    Random                random{};
    for (std::size_t i{}; i < SOUND_FRAMES; ++i)
    {
        noise[0][i] = random.next(-0.25f, 0.25f);
        noise[1][i] = noise[0][i];
    }

    click[0][4410] = 0.5f;
    click[1][4410] = 0.5f;

    auto level = [](std::span<float> audio) noexcept
    {
        double total{};
        for (auto &&sample : audio)
        {
            total += (double)sample * sample;
        }

        return 10.0 * std::log10(total / (double)audio.size());
    };

    auto input_level = level(std::span{noise[0]}.subspan(44100));
    for (auto &&size : {20.0f, 100.0f, 300.0f})
    {
        // One is between two percents, like automation can be.
        for (auto &&decay : {0.5f, 0.7f, 0.8f, 0.9f, 0.925f, 0.95f, 0.97f})
        {
            RackSettings reverb{.has_reverb = true, .reverb_size = size, .reverb_decay = decay, .reverb_mix = 0.5f};
            m_effect->prepare(44100.0, {.preset = 0, .delay = {}, .rack = reverb});
            EXPECT_NEAR(level(std::span{run(noise)[0]}.subspan(44100)), input_level, 4.0) << size << " ms, " << decay;

            // At full mix, none of the input is left.
            reverb.reverb_mix = 1.0f;
            m_effect->prepare(44100.0, {.preset = 0, .delay = {}, .rack = reverb});
            auto output = run(click)[0];
            EXPECT_LT(peak(std::span{output}.subspan(4410 + (std::size_t)m_effect->latency() - 20, 40)), 0.1f) << size << " ms, " << decay;
        }
    }
}

// The engine clips when sound adds up in its reverb, and then taking the input back out leaves some of it behind.
TEST_F(EffectTest, ReverbStaysCleanWhenLoud)
{
    constexpr std::size_t SOUND_FRAMES = 88200;

    // As loud as the input knob can make it.
    auto click     = make_silence(SOUND_FRAMES);
    click[0][4410] = 15.8f;
    click[1][4410] = 15.8f;

    auto sine = [](float level) noexcept { return make_tone(SOUND_FRAMES, SOUND_FRAMES, level, 440.0); };

    for (auto &&decay : {0.5f, 0.8f, 0.925f, 0.97f})
    {
        RackSettings reverb{.has_reverb = true, .reverb_decay = decay, .reverb_mix = 1.0f};
        auto         render = [&](const StereoAudio &input)
        {
            m_effect->prepare(44100.0, {.preset = 0, .delay = {}, .rack = reverb});

            return run(input)[0];
        };

        auto output = render(click);
        EXPECT_LT(peak(std::span{output}.subspan(4410 + (std::size_t)m_effect->latency() - 20, 40)), 0.2f) << decay;

        // The engine always rounds down, which adds up to a small constant offset.
        EXPECT_LT(largest_difference(render(sine(0.5f)), render(sine(0.05f)), 10.0f), 0.1f) << decay;
    }
}

// The rack sets engine parameters by position, so a wrong one would leave a knob dead or change something else.
TEST_F(EffectTest, RackKnobsChangeTheRightThing)
{
    constexpr std::size_t SOUND_FRAMES = 66150;
    auto                  sine         = make_tone(SOUND_FRAMES, SOUND_FRAMES, 0.25f, 440.0);
    auto                  noise        = make_silence(SOUND_FRAMES * 2);
    Random                random{};
    for (std::size_t i{}; i < SOUND_FRAMES; ++i)
    {
        noise[0][i] = random.next(-0.25f, 0.25f);
        noise[1][i] = noise[0][i];
    }

    auto render = [&](const StereoAudio &input, const RackSettings &rack)
    {
        m_effect->prepare(44100.0, {.preset = 0, .delay = {}, .rack = rack});

        return run(input)[0];
    };

    // How much the level moves between pieces of 10 ms.
    auto wobble = [](const std::vector<float> &audio)
    {
        constexpr std::size_t PIECE_FRAMES = 441;
        float                 total{};
        auto                  previous = peak(std::span{audio}.subspan(22050, PIECE_FRAMES));
        for (std::size_t i = 22050 + PIECE_FRAMES; i + PIECE_FRAMES <= SOUND_FRAMES; i += PIECE_FRAMES)
        {
            auto level  = peak(std::span{audio}.subspan(i, PIECE_FRAMES));
            total      += std::abs(level - previous);
            previous    = level;
        }

        return total;
    };

    // Starts 200 ms after the noise ends.
    auto tail     = [](const std::vector<float> &audio) { return std::span{audio}.subspan(SOUND_FRAMES + 8820, 8820); };
    auto loudness = [](std::span<const float> audio) noexcept
    {
        double total{};
        for (auto &&sample : audio)
        {
            total += std::abs(sample);
        }

        return total;
    };

    auto brightness = [&](std::span<const float> audio) noexcept
    {
        double total{};
        for (std::size_t i = 1; i < audio.size(); ++i)
        {
            total += std::abs(audio[i] - audio[i - 1]);
        }

        return total / loudness(audio);
    };

    RackSettings slow{.has_chorus = true, .chorus_rate = 0.5f, .chorus_mix = 1.0f};
    auto         fast = slow;
    fast.chorus_rate  = 8.0f;
    EXPECT_GT(wobble(render(sine, fast)), wobble(render(sine, slow)) * 2.0f);

    // The phase of the note jumps wherever two slices join. Counts the jumps in one second.
    auto joins = [&](float slice_milliseconds)
    {
        constexpr std::size_t PIECE_FRAMES = 441;
        RackSettings          pitch{.has_pitch = true, .semitones = 5.0f, .slice_milliseconds = slice_milliseconds};
        auto                  audio = render(sine, pitch);
        auto                  step  = -2.0 * std::numbers::pi * 440.0 * std::exp2(5.0 / 12.0) / 44100.0;

        std::complex<double> previous{};
        std::size_t          count{};
        bool                 is_jumping{};
        for (std::size_t i = 22050; i + PIECE_FRAMES <= SOUND_FRAMES; i += PIECE_FRAMES)
        {
            std::complex<double> phase{};
            for (std::size_t j{}; j < PIECE_FRAMES; ++j)
            {
                phase += (double)audio[i + j] * std::polar(1.0, step * (double)(i + j));
            }

            // A join in the middle of a piece moves two pieces in a row.
            bool has_jumped = previous != 0.0 && std::abs(std::arg(phase * std::conj(previous))) > 0.2;
            if (has_jumped && !is_jumping)
            {
                ++count;
            }

            is_jumping = has_jumped;
            previous   = phase;
        }

        return count;
    };
    EXPECT_NEAR(joins(50.0f), 20, 1);
    EXPECT_NEAR(joins(100.0f), 10, 1);

    RackSettings reverb{.has_reverb = true, .reverb_decay = 0.8f, .reverb_mix = 1.0f};

    auto small        = reverb;
    auto large        = reverb;
    small.reverb_size = 20.0f;
    large.reverb_size = 300.0f;
    EXPECT_GT(loudness(tail(render(noise, large))), loudness(tail(render(noise, small))) * 2.0);

    auto brief           = reverb;
    auto lasting         = reverb;
    brief.reverb_decay   = 0.3f;
    lasting.reverb_decay = 0.95f;
    EXPECT_GT(loudness(tail(render(noise, lasting))), loudness(tail(render(noise, brief))) * 4.0);

    auto dark           = reverb;
    auto bright         = reverb;
    dark.reverb_decay   = 0.95f;
    bright.reverb_decay = 0.95f;
    dark.reverb_tone    = 1000.0f;
    bright.reverb_tone  = 16000.0f;
    EXPECT_GT(brightness(tail(render(noise, bright))), brightness(tail(render(noise, dark))) * 1.5);

    RackSettings diffuse{.has_diffusor = true, .diffusor_mix = 1.0f};

    auto narrow          = diffuse;
    auto wide            = diffuse;
    narrow.diffusor_size = 0.1f;
    wide.diffusor_size   = 1.0f;
    EXPECT_GT(loudness(tail(render(noise, wide))), loudness(tail(render(noise, narrow))) * 2.0);
    for (auto &&mix : {0.25f, 0.5f, 1.0f})
    {
        wide.diffusor_mix = mix;
        EXPECT_NEAR(loudness(render(noise, wide)) / loudness(noise[0]), 1.0, 0.05) << mix;
    }
}

// The engine's pitch shifter runs out of sound with long slices, which left holes in the output.
TEST_F(EffectTest, PitchLeavesNoGaps)
{
    auto input = make_tone(88200, 88200, 0.25f, 440.0);

    for (auto &&semitones : {-12.0f, -7.0f, 0.0f, 7.0f, 12.0f})
    {
        for (auto &&slice_milliseconds : {20.0f, 30.0f, 50.0f, 80.0f})
        {
            RackSettings pitch{.has_pitch = true, .semitones = semitones, .slice_milliseconds = slice_milliseconds};
            m_effect->prepare(44100.0, {.preset = 0, .delay = {}, .rack = pitch});

            std::size_t longest{};
            std::size_t silent_frames{};
            auto        output = run(input);
            for (auto &&sample : std::span{output[0]}.subspan(44100))
            {
                silent_frames = std::abs(sample) < 0.002f ? silent_frames + 1 : 0;
                longest       = std::max(longest, silent_frames);
            }

            EXPECT_LT(longest, 220) << semitones << " semitones, " << slice_milliseconds << " ms";
        }
    }
}

TEST_F(EffectTest, EchoEffectsBuildUpOnTheBeat)
{
    // Long enough that the echoes don't run into each other.
    constexpr std::size_t DELAY_FRAMES = 66150;
    constexpr std::size_t SOUND_FRAMES = 200;

    auto input = make_tone(DELAY_FRAMES * 5, SOUND_FRAMES, 0.5f, 440.0);

    struct Echo
    {
        // In frames after the time it should start.
        double middle{};

        double spread{};
        double level{};

        // How much the sides differ, against what they share.
        double width{};

        float peak{};
    };

    // Returns one echo, starting at 1.
    auto echo = [&](const StereoAudio &audio, std::size_t number)
    {
        auto   latency = (std::size_t)m_effect->latency();
        auto   start   = latency + DELAY_FRAMES * number - 8820;
        auto   part    = std::span{audio[0]}.subspan(start, DELAY_FRAMES);
        auto   right   = std::span{audio[1]}.subspan(start, DELAY_FRAMES);
        double energy{};
        double sum{};
        double squares{};
        double middle_energy{};
        double side_energy{};
        for (std::size_t i{}; i < part.size(); ++i)
        {
            auto weight    = (double)part[i] * part[i];
            auto time      = (double)i - 8820.0;
            middle_energy += std::pow((double)part[i] + right[i], 2.0);
            side_energy   += std::pow((double)part[i] - right[i], 2.0);
            energy        += weight;
            sum           += weight * time;
            squares       += weight * time * time;
        }

        auto middle = sum / energy;

        return Echo{
            .middle = middle,
            .spread = std::sqrt(squares / energy - middle * middle),
            .level  = std::sqrt(energy),
            .width  = std::sqrt(side_energy / middle_energy),
            .peak   = peak(part)
        };
    };

    auto render = [&](float diffusion, float chorus, float drive_decibels, float feedback = 0.8f, std::uint32_t seed = DEFAULT_SEED)
    {
        DelaySettings delay{
            .mode              = DelayMode::Standard,
            .time_milliseconds = 1500.0f,
            .feedback          = feedback,
            .filter            = DelayFilter::Off,
            .diffusion         = diffusion,
            .chorus            = chorus,
            .drive_decibels    = drive_decibels
        };
        m_effect->prepare(44100.0, {.preset = 0, .delay = delay, .seed = seed});

        // The effects fade in over the first block, and the chorus moves both sides together at first.
        run(make_silence(DELAY_FRAMES * 3));

        return run(input);
    };

    auto plain    = render(0.0f, 0.0f, 0.0f);
    auto diffused = render(1.0f, 0.0f, 0.0f);

    // High feedback gets limited, which would hide echoes that fade too slowly.
    auto half       = render(0.5f, 0.0f, 0.0f, 0.5f);
    auto half_plain = render(0.0f, 0.0f, 0.0f, 0.5f);
    auto driven     = render(0.0f, 0.0f, 24.0f);

    // Anything less than this is hard to hear.
    EXPECT_GT(echo(diffused, 1).spread, 44.1 * 30.0);
    EXPECT_GT(echo(diffused, 4).spread, echo(diffused, 1).spread * 1.5);

    // The chorus wobbles at random, so a single seed says little about it.
    struct Wobble
    {
        // In milliseconds.
        double lateness{};

        double decibels{};
        double width{};
    };

    constexpr std::uint32_t SEED_COUNT = 20;
    std::array<Wobble, 4>   wobbles{};
    for (std::uint32_t seed = 1; seed <= SEED_COUNT; ++seed)
    {
        auto wobbly = render(0.0f, 1.0f, 0.0f, 0.5f, seed);
        for (std::size_t i{}; i < wobbles.size(); ++i)
        {
            auto wet             = echo(wobbly, i + 1);
            auto dry             = echo(half_plain, i + 1);
            wobbles[i].lateness += (wet.middle - dry.middle) / 44.1 / SEED_COUNT;
            wobbles[i].decibels += to_decibels(wet.level / dry.level) / SEED_COUNT;
            wobbles[i].width    += wet.width / SEED_COUNT;
        }
    }

    EXPECT_GT(wobbles[0].width, 0.3);
    EXPECT_GT(wobbles[3].width, wobbles[0].width);
    for (auto &&wobble : wobbles)
    {
        EXPECT_NEAR(wobble.lateness, 0.0, 1.0);
        EXPECT_NEAR(wobble.decibels, 0.0, 3.0);
    }

    for (std::size_t i = 1; i <= 4; ++i)
    {
        EXPECT_NEAR(to_decibels(echo(diffused, i).level / echo(plain, i).level), 0.0, 3.0) << i;
        EXPECT_NEAR(to_decibels(echo(half, i).level / echo(half_plain, i).level), 0.0, 6.0) << i;
    }

    // Clipping flattens the sine, so it has more energy for the same peak.
    EXPECT_LT(echo(driven, 1).peak, echo(plain, 1).peak);
    for (std::size_t i = 1; i <= 4; ++i)
    {
        auto expected = echo(plain, i).middle;
        EXPECT_NEAR(echo(driven, i).middle, expected, 44.1 * 2.0) << i;

        // After that, each one is so long that it runs into the next.
        if (i <= 2)
        {
            EXPECT_NEAR(echo(diffused, i).middle, expected, 44.1 * 10.0) << i;
        }
    }
}

TEST_F(EffectTest, DriveKeepsOldEchoesAtTheirLevel)
{
    auto input = make_tone(11025, 11025, 0.5f, 440.0);

    auto silence      = make_silence(44100 * 2);
    auto loudest_echo = [&](float drive_before, float drive_after)
    {
        DelaySettings delay{
            .mode = DelayMode::Standard, .time_milliseconds = 500.0f, .feedback = 0.8f, .filter = DelayFilter::Off, .drive_decibels = drive_before
        };
        m_effect->prepare(44100.0, {.preset = 0, .delay = delay});
        run(input);

        // Lets the end of the original sound out, so only echoes are left.
        run(make_silence(5000));
        delay.drive_decibels = drive_after;
        m_effect->set({.preset = 0, .delay = delay});

        return peak(run(silence)[0]);
    };

    // Drive changes how loud an echo is to begin with, so each case has its own level to keep.
    for (auto &&[before, after] : {std::pair{0.0f, 36.0f}, std::pair{36.0f, 0.0f}})
    {
        auto unchanged = loudest_echo(before, before);
        auto loudest   = loudest_echo(before, after);
        EXPECT_LT(loudest, unchanged * 1.02f) << before;
        EXPECT_GT(loudest, unchanged * 0.9f) << before;
    }
}

TEST_F(EffectTest, EchoesNeverGrow)
{
    auto   noise = make_silence(44100);
    Random random{};
    for (std::size_t i{}; i < noise[0].size(); ++i)
    {
        noise[0][i] = random.next(-0.5f, 0.5f);
        noise[1][i] = random.next(-0.5f, 0.5f);
    }

    auto silence = make_silence(44100 * 5);
    for (auto &&mode : {DelayMode::Standard, DelayMode::PingPong})
    {
        for (auto &&filter : {DelayFilter::Off, DelayFilter::Lowpass, DelayFilter::Highpass, DelayFilter::Bandpass})
        {
            for (auto &&drive_decibels : {0.0f, 12.0f, 36.0f})
            {
                DelaySettings delay{
                    .mode              = mode,
                    .time_milliseconds = 100.0f,
                    .feedback          = 0.95f,
                    .filter            = filter,
                    .tone_hertz        = 1000.0f,
                    .diffusion         = 1.0f,
                    .chorus            = 1.0f,
                    .drive_decibels    = drive_decibels
                };
                m_effect->prepare(44100.0, {.preset = 0, .delay = delay});
                run(noise);
                auto first  = run(silence);
                auto second = run(silence);
                EXPECT_LT(peak(second[0]), peak(first[0]) * 0.5f) << (std::int32_t)mode << ' ' << (std::int32_t)filter << ' ' << drive_decibels;
            }
        }
    }
}

// Small buffers play the old input for a new preset in pieces, which can't change the sound.
TEST_F(EffectTest, SoundsTheSameWithEveryBufferSize)
{
    constexpr std::size_t FRAME_COUNT  = 44800;
    constexpr std::size_t CHANGE_FRAME = 22400;
    auto                  tone         = make_tone(FRAME_COUNT, 24000, 0.25f, 440.0);
    auto                  play         = [&](std::size_t slot, std::size_t buffer_size)
    {
        auto output = make_silence(FRAME_COUNT);
        m_effect->prepare(ENGINE_SAMPLE_RATE, {});
        for (std::size_t i{}; i < FRAME_COUNT; i += buffer_size)
        {
            if (i == CHANGE_FRAME)
            {
                m_effect->set({.preset = slot});
            }

            m_effect->process({tone[0].data() + i, tone[1].data() + i}, {output[0].data() + i, output[1].data() + i}, buffer_size);
        }

        return output;
    };

    auto &catalog = m_effect->catalog();
    for (std::size_t i = 1; i < PRESET_SLOT_COUNT; ++i)
    {
        if (catalog[i].is_available && !catalog[i].is_room && catalog[i].mix == nullptr)
        {
            EXPECT_TRUE(play(i, 64) == play(i, 448)) << catalog.title(i);
        }
    }
}

// A new preset plays the old sound first, while newer sound keeps coming in. We found that this could replace the oldest part before it was played.
TEST_F(EffectTest, NewPresetsPlayTheOldSoundInOrder)
{
    // Preset 0 is always off.
    constexpr auto *PRESETS = "{ 0 LINEAR 0.2 0.7 0 0 80 0.5 { DLY PLAIN 300 0.8 1 LP 3000 0 LO 0 0 0 } }"
                              "{ 1 LINEAR 0.2 0.7 0 0 80 0.5 { DLY PLAIN 300 0.8 1 LP 3000 0 LO 0 0 0 } }";

    auto engine = Engine::load(find_engine_directory().value(), {PRESETS});
    ASSERT_TRUE(engine) << engine.error();

    constexpr std::size_t CHANGE_BLOCK = 100;
    constexpr std::size_t FIRST_BLOCK  = CHANGE_BLOCK - FadingSlot::TAIL_REPLAY_BLOCKS;

    // This starts with the oldest block that a new preset gets, and never waits.
    auto       expected_slot = engine.value()->allocate(1);
    FadingSlot slot{*engine.value(), 1, FadingSlot::TAIL_REPLAY_BLOCKS};

    Random      random{};
    std::size_t compared_blocks{};
    for (std::size_t i{}; i < CHANGE_BLOCK * 2; ++i)
    {
        Block block{};
        for (auto &&frame : block)
        {
            frame = {.left = random.next(-8000, 8000), .right = random.next(-8000, 8000)};
        }

        auto input    = block;
        auto expected = block;
        if (i == FIRST_BLOCK)
        {
            fade_in(expected);
        }

        if (i >= FIRST_BLOCK)
        {
            engine.value()->process(expected_slot, expected);
        }

        if (i == CHANGE_BLOCK)
        {
            slot.start(1);
        }

        bool is_done = i > CHANGE_BLOCK && !slot.is_fading();
        slot.process(block);
        if (is_done)
        {
            ASSERT_NE(block, input) << i;
            ASSERT_EQ(block, expected) << i;
            ++compared_blocks;
        }
    }

    EXPECT_GT(compared_blocks, CHANGE_BLOCK / 2);
    engine.value()->release(expected_slot);
}

// Every change makes a new reverb, which has no sound in it yet. We found that this cut off the old one's tail.
TEST_F(EffectTest, KeepsItsTailWhenAKnobMoves)
{
    EffectSettings before{.rack = {.has_reverb = true, .reverb_decay = 0.95f, .reverb_mix = 1.0f}};

    auto after             = before;
    after.rack.reverb_size = 99.0f;

    auto expected = tail_level(*m_effect, before, before);
    ASSERT_GT(expected, 0.001f);
    EXPECT_GT(tail_level(*m_effect, before, after), expected * 0.5f);

    std::vector<std::size_t> slots{};
    for (std::size_t i{}; i < PRESET_SLOT_COUNT; ++i)
    {
        auto &preset = m_effect->catalog()[i];
        if (preset.is_available && preset.effects.types[0] == ProcessorType::Reverb)
        {
            slots.emplace_back(i);
        }
    }

    EXPECT_GT(count_kept_tails(*m_effect, slots), 0u);
}

// We found that moving a knob cut off the echoes of everything that played more than a second ago.
TEST_F(EffectTest, KeepsOldEchoesWhenAKnobMoves)
{
    std::vector<std::size_t> slots{};
    for (std::size_t i{}; i < PRESET_SLOT_COUNT; ++i)
    {
        auto &preset = m_effect->catalog()[i];
        if (preset.is_available && preset.engine_preset != 0 && preset.mix == nullptr && !preset.is_room)
        {
            slots.emplace_back(i);
        }
    }

    EXPECT_GT(count_kept_echoes(*m_effect, slots), 0u);
}

// We found that removing an added effect cut off the echoes of the ones added after it.
TEST_F(EffectTest, KeepsEchoesWhenAnotherEffectIsRemoved)
{
    std::size_t count{};
    for (std::size_t i{}; i < PRESET_SLOT_COUNT; ++i)
    {
        auto &preset = m_effect->catalog()[i];
        auto  added  = preset.effects;
        if (!preset.is_available || preset.engine_preset == 0 || !added.can_reorder)
        {
            continue;
        }

        auto removed = added.add(ProcessorType::Filter);
        auto kept    = added.add(ProcessorType::Delay);
        if (!removed || !kept)
        {
            continue;
        }

        SCOPED_TRACE(m_effect->catalog().label(i));

        // Turned off, it doesn't change the sound, so removing it shouldn't either.
        auto before                    = added.values;
        before.is_off[removed.value()] = true;
        lengthen_delay(ProcessorType::Delay, before.processors[kept.value()]);

        before                       = clean_values(preset.effects, before);
        auto after                   = before;
        after.added[removed.value()] = ProcessorType::None;
        after                        = clean_values(preset.effects, after);

        constexpr std::size_t WAIT_FRAMES = 3 * 44100;
        auto expected = tail_level(*m_effect, {.preset = i, .preset_values = before}, {.preset = i, .preset_values = before}, WAIT_FRAMES);
        if (expected < 0.001f)
        {
            continue;
        }

        auto level = tail_level(*m_effect, {.preset = i, .preset_values = before}, {.preset = i, .preset_values = after}, WAIT_FRAMES);
        EXPECT_GT(level, expected * 0.7f);
        EXPECT_LT(level, expected * 1.4f);
        ++count;
    }

    EXPECT_GT(count, 0u);
}

TEST_F(EffectTest, ForgetsReverbWhenItIsOff)
{
    EffectSettings on{.rack = {.has_reverb = true, .reverb_decay = 0.97f, .reverb_mix = 1.0f}};
    m_effect->prepare(44100.0, on);

    auto silence = make_silence(44100);
    auto input   = silence;
    std::ranges::fill(input[0], 0.5f);
    input[1] = input[0];
    run(input);

    m_effect->set({});
    run(silence);

    m_effect->set(on);
    for (auto &&channel : run(silence))
    {
        EXPECT_LT(peak(channel), 0.001f);
    }
}

// Leaves the bits alone, since rounding is supposed to make steps.
TEST_F(EffectTest, ChangesQualityWithoutClicks)
{
    EffectSettings settings{};
    m_effect->prepare(44100.0, settings);

    auto change = [&](std::size_t i) noexcept
    {
        settings.quality = {.is_on = i % 4 != 0, .rate = (SoundRate)(i % 3), .bits = 16, .is_mono = i % 5 < 2};
        m_effect->set(settings);
    };

    // The sine itself moves by up to 0.004 per sample.
    EXPECT_LT(largest_step(play_sine(*m_effect, 60, 3000, 110.0, change)), 0.01f);
}

// A codec's sound has to come out as late as the plugin says, or it drifts away from the dry sound and the rest of the project.
TEST_F(EffectTest, VoiceIsAsLateAsItSays)
{
    // Low noise, which both codecs can follow. It never repeats, so only one place matches.
    auto   input = make_silence(66150);
    Random random{};
    float  smooth{};
    float  smoother{};
    for (std::size_t i{}; i < input[0].size(); ++i)
    {
        smooth      += (random.next(-1.0f, 1.0f) - smooth) * 0.08f;
        smoother    += (smooth - smoother) * 0.08f;
        input[0][i]  = smoother * 2.0f;
        input[1][i]  = input[0][i];
    }

    m_effect->prepare(44100.0, {});
    auto dry = run(input);

    // Returns how late `wet` matches the dry sound best, and how well from 0 to 1.
    auto find_match = [&](const StereoAudio &wet) noexcept
    {
        std::pair<std::int32_t, double> best{};
        for (std::int32_t i{}; i < 2000; ++i)
        {
            double product{};
            double dry_power{};
            double wet_power{};
            for (std::size_t j = 22050; j < 55125; j += 3)
            {
                auto dry_sample  = (double)dry[0][j];
                auto wet_sample  = (double)wet[0][j + (std::size_t)i];
                product         += dry_sample * wet_sample;
                dry_power       += dry_sample * dry_sample;
                wet_power       += wet_sample * wet_sample;
            }

            auto match = product / std::sqrt(dry_power * wet_power + 1e-9);
            if (match > best.second)
            {
                best = {i, match};
            }
        }

        return best;
    };

    auto check = [&](const VoiceSettings &voice, double smallest_match)
    {
        m_effect->prepare(44100.0, {.voice = voice});
        auto [late, match] = find_match(run(input));
        EXPECT_NEAR(late, m_effect->voice_delay(voice), 8);
        EXPECT_GT(match, smallest_match);

        return match;
    };

    // The codecs make something up for lost packets, so there's still sound, but it has nothing to do with the input.
    auto match_without_packets = [&](VoiceCodec codec)
    {
        m_effect->prepare(44100.0, {.voice = {.is_on = true, .codec = codec, .packet_loss = 1.0f}});

        return find_match(run(input)).second;
    };

    VoiceCodecs codecs{};
    ASSERT_TRUE(codecs.has(VoiceCodec::Celt));
    for (auto &&rate : {SoundRate::Khz11, SoundRate::Khz22})
    {
        SCOPED_TRACE((std::int32_t)rate);
        auto clean = check({.is_on = true, .rate = rate, .kilobits = 22.0f}, 0.9);
        auto rough = check({.is_on = true, .rate = rate, .kilobits = 5.0f}, 0.4);
        EXPECT_GT(clean, rough + 0.02);
    }

    EXPECT_LT(match_without_packets(VoiceCodec::Celt), 0.3);
    if (is_missing(GARRYS_MOD_APP_ID))
    {
        GTEST_SKIP() << "Garry's Mod isn't installed, so only CELT was tested.";
    }

    ASSERT_TRUE(codecs.has(VoiceCodec::Speex)) << codecs.error(VoiceCodec::Speex);

    for (std::size_t i = 1; i < 5; ++i)
    {
        SCOPED_TRACE(i);
        check({.is_on = true, .codec = VoiceCodec::Speex, .speex_bitrate = i}, 0.4);
    }

    EXPECT_LT(match_without_packets(VoiceCodec::Speex), 0.3);
}

// Switching codecs restarts them from silence, which would leave a hole or a click without the fade.
TEST_F(EffectTest, ChangesVoiceWithoutGaps)
{
    m_effect->prepare(44100.0, {});

    auto change = [&](std::size_t i) noexcept
    {
        m_effect->set({
            .voice = {
                .is_on         = i % 5 != 0,
                .codec         = (VoiceCodec)(i / 2 % 2),
                .rate          = (SoundRate)(i % 2),
                .kilobits      = i % 3 == 0 ? 8.0f : 22.0f,
                .speex_bitrate = 1 + i % 4
            },
        });
    };

    constexpr std::size_t PART_FRAMES = 4410;
    auto                  output      = play_sine(*m_effect, 80, PART_FRAMES, 220.0, change);

    // The sine itself moves by up to 0.008 per sample, and the codecs add some noise.
    EXPECT_LT(largest_step(output), 0.05f);

    // The first ones still have the latency's silence in them.
    float quietest = 1.0f;
    for (std::size_t i = PART_FRAMES * 2; i + 441 <= output.size(); i += 441)
    {
        quietest = std::min(quietest, peak(std::span{output}.subspan(i, 441)));
    }

    EXPECT_GT(quietest, 0.1f);
}

// The fade that hides clicks is only for changes, so the start of a song or an export shouldn't get through at full quality.
TEST_F(EffectTest, StartsAtTheChosenQuality)
{
    auto input = make_tone(4410, 4410, 0.5f, 12000.0);

    m_effect->prepare(44100.0, {.quality = {.is_on = true, .rate = SoundRate::Khz11, .bits = 16}});
    EXPECT_LT(peak(run(input)[0]), 0.05f);
}

// Lower rates take out what they can't store, and the game's averaging leaves a quieter mirror image above it.
TEST_F(EffectTest, QualityLimitsTheSampleRate)
{
    auto level = [&](QualitySettings quality, double hertz)
    {
        m_effect->prepare(44100.0, {.quality = quality});
        auto output = run(make_tone(44100, 44100, 0.5f, hertz));

        return peak({output[0].begin() + 22050, output[0].end()});
    };

    EXPECT_NEAR(level({.is_on = true, .rate = SoundRate::Khz11, .bits = 16}, 500.0), 0.5f, 0.02f);
    EXPECT_NEAR(level({.is_on = true, .rate = SoundRate::Khz22, .bits = 16}, 500.0), 0.5f, 0.02f);
    EXPECT_LT(level({.is_on = true, .rate = SoundRate::Khz11, .bits = 16}, 6000.0), 0.01f);
    EXPECT_GT(level({.is_on = true, .rate = SoundRate::Khz22, .bits = 16}, 6000.0), 0.3f);
    EXPECT_LT(level({.is_on = true, .rate = SoundRate::Khz22, .bits = 16}, 12000.0), 0.01f);
    EXPECT_NEAR(level({.is_on = true, .rate = SoundRate::Khz44, .bits = 16}, 12000.0), 0.5f, 0.02f);

    // Two bits only leave steps of half of full scale.
    EXPECT_NEAR(level({.is_on = true, .rate = SoundRate::Khz44, .bits = 2}, 500.0), 0.5f, 0.001f);
}

TEST_F(EffectTest, QualityMixesToMono)
{
    auto input = make_silence(4410);
    for (std::size_t i{}; i < input[0].size(); ++i)
    {
        input[0][i] = 0.6f * sine_at(i, 440.0);
        input[1][i] = 0.2f * sine_at(i, 440.0);
    }

    m_effect->prepare(44100.0, {.quality = {.is_on = true, .rate = SoundRate::Khz44, .bits = 16, .is_mono = true}});
    auto output = run(input);
    EXPECT_EQ(output[0], output[1]);
    EXPECT_NEAR(peak(output[0]), 0.4f, 0.001f);
}

// The engine's own threshold is off by a fixed amount, so without a correction it stops working below about -30 dB.
TEST_F(EffectTest, GateOpensAtItsThreshold)
{
    for (auto &&threshold : {-50.0f, -40.0f, -30.0f, -10.0f, 0.0f})
    {
        for (auto &&difference : {-4.0f, 2.0f})
        {
            auto input = make_silence(44100);
            auto level = to_linear(threshold + difference);
            for (std::size_t i{}; i < input[0].size(); ++i)
            {
                input[0][i] = level * sine_at(i, 440.0);
                input[1][i] = -input[0][i];
            }

            EffectSettings settings{.rack = {.has_gate = true, .gate_decibels = threshold}};
            m_effect->prepare(44100.0, settings);
            auto output = run(input);
            for (std::size_t i{}; i < 2; ++i)
            {
                // An open gate leaves the sound alone, and a closed one is silent.
                float largest_error{};
                for (std::size_t j = 22050; j < input[i].size(); ++j)
                {
                    auto expected = difference > 0.0f ? input[i][j - (std::size_t)m_effect->latency()] : 0.0f;
                    largest_error = std::max(largest_error, std::abs(output[i][j] - expected));
                }

                EXPECT_LT(largest_error, 0.001f + level * 0.01f) << threshold << " dB, " << difference;
            }
        }
    }
}

TEST_F(EffectTest, FilterFollowsItsSlope)
{
    // Returns how much louder a note comes out, in decibels.
    auto response = [&](FilterKind kind, Slope slope, double hertz)
    {
        auto input = make_tone(22050, 22050, 0.5f, hertz);

        EffectSettings settings{.rack = {.has_filter = true, .filter_kind = kind, .filter_slope = slope}};
        m_effect->prepare(44100.0, settings);

        return to_decibels(peak(std::span{run(input)[0]}.subspan(11025)) / 0.5f);
    };

    for (std::size_t i{}; i < 4; ++i)
    {
        auto slope = (Slope)i;
        auto cut   = -6.0f * (float)(i + 1);

        // The slope takes a while to get this steep, so this is only close enough to tell them apart.
        EXPECT_NEAR(response(FilterKind::Lowpass, slope, 4000.0) - response(FilterKind::Lowpass, slope, 2000.0), cut, 3.0f) << i;
        EXPECT_NEAR(response(FilterKind::Highpass, slope, 250.0) - response(FilterKind::Highpass, slope, 500.0), cut, 3.0f) << i;
        EXPECT_NEAR(response(FilterKind::Lowpass, slope, 100.0), 0.0f, 0.5f) << i;
        EXPECT_NEAR(response(FilterKind::Highpass, slope, 10000.0), 0.0f, 0.5f) << i;
        EXPECT_NEAR(response(FilterKind::Bandpass, slope, 1000.0), 0.0f, 0.5f) << i;
        EXPECT_LT(response(FilterKind::Bandpass, slope, 100.0), -11.0f) << i;
        EXPECT_LT(response(FilterKind::Bandpass, slope, 10000.0), -11.0f) << i;
    }
}

// Running the filter at a low level keeps loud sounds from overflowing it, but it would make quiet ones rough.
TEST_F(EffectTest, FiltersKeepQuietSoundsClean)
{
    constexpr std::size_t FRAMES = 22050;

    // Returns how loud everything but the note itself is, in decibels.
    auto noise = [&](const EffectSettings &settings, double hertz)
    {
        auto angle = [&](std::size_t i) noexcept { return (double)i * 2.0 * std::numbers::pi * hertz / 44100.0; };
        auto input = make_silence(FRAMES * 3);
        for (std::size_t i{}; i < input[0].size(); ++i)
        {
            input[0][i] = 0.00316f * (float)std::sin(angle(i));
            input[1][i] = input[0][i];
        }

        m_effect->prepare(44100.0, settings);
        auto   output = run(input)[0];
        double sine{};
        double cosine{};
        for (std::size_t i = FRAMES * 2; i < output.size(); ++i)
        {
            sine   += output[i] * std::sin(angle(i)) * 2.0 / FRAMES;
            cosine += output[i] * std::cos(angle(i)) * 2.0 / FRAMES;
        }

        double sum{};
        for (std::size_t i = FRAMES * 2; i < output.size(); ++i)
        {
            sum += std::pow(output[i] - sine * std::sin(angle(i)) - cosine * std::cos(angle(i)), 2.0);
        }

        EXPECT_GT(std::hypot(sine, cosine), 0.001);

        return 10.0 * std::log10(sum * 2.0 / FRAMES);
    };

    struct Note
    {
        FilterKind kind{};
        double     rack_hertz{};
        double     delay_hertz{};
    };

    for (auto &&[kind, rack_hertz, delay_hertz] : std::to_array<Note>({
             {.kind = FilterKind::Lowpass, .rack_hertz = 40.0, .delay_hertz = 100.0},
             {.kind = FilterKind::Highpass, .rack_hertz = 440.0, .delay_hertz = 440.0},
             {.kind = FilterKind::Bandpass, .rack_hertz = 60.0, .delay_hertz = 200.0},
         }))
    {
        EffectSettings rack{.rack = {.has_filter = true, .filter_kind = kind, .cutoff_hertz = 60.0f}};
        EXPECT_LT(noise(rack, rack_hertz), -84.0) << (std::int32_t)kind;

        EffectSettings delay{
            .delay = {.mode = DelayMode::Standard, .feedback = 0.0f, .filter = (DelayFilter)((std::int32_t)kind + 1), .tone_hertz = 200.0f}
        };
        EXPECT_LT(noise(delay, delay_hertz), -84.0) << (std::int32_t)kind;
    }
}

// Turning the delay off clears its filter, which has to keep its levels for the next time.
TEST_F(EffectTest, EchoesStayCleanWhenLoudAfterRestart)
{
    auto render = [&](float level)
    {
        auto input = make_silence(44100);
        for (std::size_t i{}; i < input[0].size(); ++i)
        {
            input[0][i] = level * (sine_at(i, 110.0) > 0.0f ? 1.0f : -1.0f);
            input[1][i] = input[0][i];
        }

        EffectSettings settings{.delay = {.mode = DelayMode::Standard, .tone_hertz = 200.0f}};
        m_effect->prepare(44100.0, settings);
        run(input);

        auto off       = settings;
        off.delay.mode = DelayMode::Off;
        m_effect->set(off);
        run(make_silence(44100));
        m_effect->set(settings);

        return run(input)[0];
    };

    EXPECT_LT(largest_difference(render(0.7f), render(0.035f), 20.0f), 0.05f);
}

// Loud sounds overflow the engine's filter at low cutoffs, in the echoes too.
TEST_F(EffectTest, FiltersStayCleanWhenLoud)
{
    auto render = [&](float level, const EffectSettings &settings)
    {
        auto input = make_silence(44100);
        for (std::size_t i{}; i < input[0].size(); ++i)
        {
            // Stops and starts again a few times.
            bool is_on  = i / 4410 % 3 != 2;
            input[0][i] = is_on ? level * (sine_at(i, 110.0) > 0.0f ? 1.0f : -1.0f) : 0.0f;
            input[1][i] = input[0][i];
        }

        m_effect->prepare(44100.0, settings);

        return run(input)[0];
    };

    for (auto &&kind : {FilterKind::Lowpass, FilterKind::Highpass, FilterKind::Bandpass})
    {
        EffectSettings rack{.rack = {.has_filter = true, .filter_kind = kind, .cutoff_hertz = 60.0f}};

        EffectSettings delay{.delay = {.mode = DelayMode::Standard, .filter = (DelayFilter)((std::int32_t)kind + 1), .tone_hertz = 200.0f}};

        for (auto &&settings : {rack, delay})
        {
            // Only the level should differ. The highpass makes peaks at the edges, and the echoes add to them, so a louder sound would clip.
            EXPECT_LT(largest_difference(render(0.5f, settings), render(0.025f, settings), 20.0f), 0.05f)
                << (std::int32_t)kind
                << ", "
                << (std::int32_t)settings.delay.mode;
        }
    }
}

TEST_F(EffectTest, TremoloMovesTheVolume)
{
    StereoAudio input{std::vector<float>(88200, 0.5f), std::vector<float>(88200, -0.5f)};
    for (auto &&waveform : {Waveform::Sine, Waveform::Triangle, Waveform::Square, Waveform::Saw})
    {
        for (auto &&depth : {0.5f, 1.0f})
        {
            EffectSettings settings{.rack = {.has_tremolo = true, .tremolo_waveform = waveform, .tremolo_depth = depth}};
            m_effect->prepare(44100.0, settings);
            auto output = run(input);

            std::span   settled{output[0].data() + 44100, 44100};
            float       largest_step{};
            std::size_t rise_count{};
            for (std::size_t i = 1; i < settled.size(); ++i)
            {
                auto middle   = 0.5f - depth * 0.25f;
                largest_step  = std::max(largest_step, std::abs(settled[i] - settled[i - 1]));
                rise_count   += settled[i - 1] < middle && settled[i] >= middle ? 1 : 0;
            }

            // It never makes the sound louder, and full depth goes all the way down.
            auto [lowest, highest] = std::ranges::minmax(settled);
            EXPECT_NEAR(lowest, 0.5f * (1.0f - depth), 0.02f) << (std::int32_t)waveform;
            EXPECT_NEAR(highest, 0.5f, 0.02f) << (std::int32_t)waveform;
            EXPECT_NEAR(rise_count, 4, 1) << (std::int32_t)waveform;

            // A square jumps by the whole depth in the engine.
            EXPECT_LT(largest_step, 0.015f) << (std::int32_t)waveform;
            EXPECT_NEAR(output[1][60000], -output[0][60000], 0.001f);
        }
    }
}

// In the game, a sound far away is mostly heard through the room's reverb.
TEST_F(EffectTest, MixesTheRoomInByDistance)
{
    auto tunnel = std::ranges::find(KNOWN_PRESETS, "Tunnel Large", &KnownPreset::name);
    ASSERT_NE(tunnel, KNOWN_PRESETS.end());

    auto input     = make_silence(44100);
    input[0][4410] = 0.5f;
    input[1][4410] = 0.5f;

    EffectSettings settings{.preset = (std::size_t)(tunnel - KNOWN_PRESETS.begin())};

    // Returns the reverb after the click.
    auto tail = [&](std::optional<SoundPosition> position)
    {
        settings.position = position;
        m_effect->prepare(44100.0, settings);

        return peak(std::span{run(input)[0]}.subspan(4410 + (std::size_t)m_effect->latency() + 441));
    };

    auto full = tail({});
    ASSERT_GT(full, 0.01f);
    EXPECT_NEAR(tail(SoundPosition{.degrees = 0.0f, .distance = 0.0f, .decibels = 90.0f}) / full, 0.2f, 0.02f);
    EXPECT_NEAR(tail(SoundPosition{.degrees = 0.0f, .distance = 1440.0f, .decibels = 90.0f}) / full, 0.7f, 0.02f);
    EXPECT_NEAR(tail(SoundPosition{.degrees = 0.0f, .distance = 1440.0f, .decibels = 75.0f}) / full, 0.35f, 0.02f);
}

// These also have to stay within what the engine has room for while each of them fades between two settings.
TEST_F(EffectTest, ChangesNewerEffectsWithoutClicks)
{
    EffectSettings settings{};
    m_effect->prepare(44100.0, settings);

    auto change = [&](std::size_t i) noexcept
    {
        auto &rack            = settings.rack;
        rack.has_gate         = i % 5 != 0;
        rack.gate_decibels    = -50.0f + (float)(i % 6) * 5.0f;
        rack.has_filter       = i % 4 != 0;
        rack.filter_kind      = (FilterKind)(i % 3);
        rack.filter_slope     = (Slope)(i % 4);
        rack.cutoff_hertz     = 60.0f + (float)(i % 7) * 400.0f;
        rack.has_tremolo      = i % 3 != 0;
        rack.tremolo_waveform = (Waveform)(i / 3 % 4);
        rack.tremolo_rate     = 0.5f + (float)(i % 9) * 2.0f;
        rack.tremolo_depth    = (float)(i % 5) * 0.25f;
        rack.has_diffusor     = i % 7 != 0;
        rack.diffusor_size    = 0.05f + (float)(i % 6) * 0.19f;
        rack.diffusor_mix     = (float)(i % 4) / 3.0f;
        m_effect->set(settings);
    };

    // The sine itself moves by up to 0.004 per sample.
    EXPECT_LT(largest_step(play_sine(*m_effect, 80, 4096, 110.0, change)), 0.03f);
}

TEST_F(EffectTest, ChangesRackWithoutClicks)
{
    EffectSettings settings{};
    m_effect->prepare(44100.0, settings);

    auto change = [&](std::size_t i) noexcept
    {
        auto &rack        = settings.rack;
        rack.has_chorus   = i % 4 != 0;
        rack.chorus_mix   = (float)(i % 5) * 0.2f;
        rack.chorus_rate  = 0.5f + (float)(i % 7);
        rack.has_reverb   = i % 3 != 0;
        rack.reverb_mix   = (float)(i % 4) * 0.25f;
        rack.reverb_size  = 40.0f + (float)(i % 6) * 40.0f;
        rack.reverb_decay = 0.5f;
        m_effect->set(settings);
    };

    // The sine itself moves by up to 0.004 per sample.
    EXPECT_LT(largest_step(play_sine(*m_effect, 40, 8192, 110.0, change)), 0.03f);
}

// It used to repeat the last sound for as long as the knob kept moving.
TEST_F(EffectTest, MovingPitchDoesNotRepeatOldSound)
{
    EffectSettings settings{.rack = {.has_pitch = true}};
    m_effect->prepare(44100.0, settings);
    auto level = peak(run(make_tone(44100, 44100, 0.5f, 300.0))[0]);
    ASSERT_GT(level, 0.2f);

    auto silence = make_silence(1024);
    for (std::size_t i{}; i < 40; ++i)
    {
        settings.rack.semitones = i % 2 == 0 ? 0.1f : 0.2f;
        m_effect->set(settings);
        level = peak(run(silence)[0]);
    }

    EXPECT_LT(level, 0.01f);
}

// The echoes get copied to the changed preset here, and the pitch shifter in it has to go on with the new sound.
TEST_F(EffectTest, PitchPlaysNewSoundWhileADelayMoves)
{
    std::size_t count{};
    auto       &catalog = m_effect->catalog();
    for (std::size_t slot{}; slot < PRESET_SLOT_COUNT; ++slot)
    {
        auto &preset     = catalog[slot];
        auto  with_delay = preset.effects;
        if (!preset.is_available || !std::ranges::contains(with_delay.types, ProcessorType::Pitch))
        {
            continue;
        }

        auto place = with_delay.add(ProcessorType::Delay);
        if (!place)
        {
            continue;
        }

        SCOPED_TRACE(catalog.label(slot));

        auto knobs = find_knobs(ProcessorType::Delay, with_delay.values.processors[place.value()]);
        auto time  = std::ranges::find(knobs, "Time", &PresetKnob::name);
        ASSERT_NE(time, knobs.end());

        auto play_note = [&](bool is_moving)
        {
            auto           values = with_delay.values;
            EffectSettings settings{.preset = slot, .preset_values = clean_values(preset.effects, values)};
            m_effect->prepare(44100.0, settings);
            run(make_silence(44100));

            auto change = [&](std::size_t i)
            {
                values.processors[place.value()][time->value] = is_moving ? 300.0f + (float)i : 300.0f;
                settings.preset_values                        = clean_values(preset.effects, values);
                m_effect->set(settings);
            };
            auto output = play_sine(*m_effect, 40, 1024, 300.0, change);

            return peak(std::span{output}.last(8192));
        };

        auto expected = play_note(false);
        EXPECT_GT(expected, 0.01f);
        EXPECT_GT(play_note(true), expected * 0.5f);
        ++count;
    }

    EXPECT_GT(count, 0u);
}

// Every change used to start the wave over, so it hardly moved while a knob was turned.
TEST_F(EffectTest, TremoloKeepsSwingingWhileItsRateMoves)
{
    EffectSettings settings{.rack = {.has_tremolo = true, .tremolo_rate = 2.0f, .tremolo_depth = 1.0f}};
    m_effect->prepare(44100.0, settings);

    constexpr std::size_t PART_FRAMES = 512;

    auto change = [&](std::size_t i) noexcept
    {
        settings.rack.tremolo_rate = 2.0f + (float)i / 300.0f;
        m_effect->set(settings);
    };
    auto  output   = play_sine(*m_effect, 300, PART_FRAMES, 1000.0, change);
    auto  quietest = 1.0f;
    float loudest{};
    for (auto position = PART_FRAMES * 30; position < output.size(); position += PART_FRAMES)
    {
        auto level = peak(std::span{output}.subspan(position, PART_FRAMES));
        quietest   = std::min(quietest, level);
        loudest    = std::max(loudest, level);
    }

    EXPECT_LT(quietest, 0.02f);
    EXPECT_GT(loudest, 0.23f);
}

TEST_F(EffectTest, ChorusKeepsMovingWhileItsRateMoves)
{
    EffectSettings settings{.rack = {.has_chorus = true, .chorus_rate = 1.0f, .chorus_mix = 1.0f}};
    m_effect->prepare(44100.0, settings);

    constexpr std::size_t PART_FRAMES = 512;

    auto change = [&](std::size_t i) noexcept
    {
        settings.rack.chorus_rate = 1.0f + (float)i / 400.0f;
        m_effect->set(settings);
    };

    // The delayed sine and the plain one cancel each other out more or less, depending on the delay.
    auto  output   = play_sine(*m_effect, 400, PART_FRAMES, 1000.0, change);
    auto  quietest = 1.0f;
    float loudest{};
    for (auto position = PART_FRAMES * 100; position < output.size(); position += PART_FRAMES)
    {
        auto level = peak(std::span{output}.subspan(position, PART_FRAMES));
        quietest   = std::min(quietest, level);
        loudest    = std::max(loudest, level);
    }

    EXPECT_LT(quietest, loudest * 0.7f);
}

// Every step used to play some old sound again, which didn't quite fit to the echoes. The feedback alone barely changes how loud a held note is.
TEST_F(EffectTest, MovesDiffusorsWithoutWobbling)
{
    for (std::string_view preset : {"Source: Metallic Large", "Source: Long Tunnel Diffuse Huge", "Source: Room Empty Huge"})
    {
        SCOPED_TRACE(preset);

        auto       &catalog = m_effect->catalog();
        std::size_t slot{};
        while (slot < PRESET_SLOT_COUNT && catalog.label(slot) != preset)
        {
            ++slot;
        }

        ASSERT_LT(slot, PRESET_SLOT_COUNT);

        auto &effects = catalog[slot].effects;
        ASSERT_EQ(effects.types[0], ProcessorType::Diffusor);

        constexpr std::size_t PART_FRAMES = 1024;
        constexpr std::size_t START_PART  = 100;
        auto                  move        = [&](std::size_t i)
        {
            if (i < START_PART)
            {
                return;
            }

            constexpr std::size_t FEEDBACK  = 2;
            auto                  changed   = effects.values;
            changed.processors[0][FEEDBACK] = 0.2f + 0.005f * (float)(i - START_PART);
            m_effect->set({.preset = slot, .preset_values = clean_values(effects, changed)});
        };

        // Every part has the same five waves in it, so only the preset can change how loud one is.
        m_effect->prepare(44100.0, {.preset = slot});
        auto  output = play_sine(*m_effect, START_PART + 100, PART_FRAMES, 5.0 * 44100.0 / PART_FRAMES, move);
        float previous{};
        float wobble{};
        for (auto &&part : output | std::views::drop((START_PART - 1) * PART_FRAMES) | std::views::chunk(PART_FRAMES))
        {
            auto level = std::sqrt(std::ranges::fold_left(part, 0.0f, [](float sum, float sample) { return sum + sample * sample; }));
            if (previous != 0.0f)
            {
                wobble = std::max(wobble, std::abs(level / previous - 1.0f));
            }

            previous = level;
        }

        // It used to be 0.07 to 0.26.
        EXPECT_LT(wobble, 0.055f);
    }
}

// Copied echoes used to start in the middle of a held note, or a new part of a diffusor started with nothing in it.
TEST_F(EffectTest, ChangesPresetValuesWithoutClicks)
{
    struct Case
    {
        std::string_view preset{};
        std::string_view knob{};
        float            factor{};
    };

    constexpr std::array CASES{
        Case{.preset = "Source: Tunnel Medium", .knob = "Stages", .factor = 2.0f},
        Case{.preset = "Source: Courtyard Diffuse Huge", .knob = "Stages", .factor = 2.0f},
        Case{.preset = "Source: Facing Away Delayed", .knob = "Time", .factor = 0.5f},
        Case{.preset = "Source: Facing Away Delayed", .knob = "Time", .factor = 0.97f},
        Case{.preset = "Source: Room Empty Huge", .knob = "Shortest delay", .factor = 0.97f},
        Case{.preset = "Source: Chamber Medium", .knob = "Size", .factor = 0.5f},
        Case{.preset = "Source: Water Large", .knob = "Depth", .factor = 10.0f},
    };

    auto &catalog = m_effect->catalog();
    for (auto &&test : CASES)
    {
        SCOPED_TRACE(std::format("{} {} {}", test.preset, test.knob, test.factor));

        std::size_t slot{};
        while (slot < PRESET_SLOT_COUNT && catalog.label(slot) != test.preset)
        {
            ++slot;
        }

        ASSERT_LT(slot, PRESET_SLOT_COUNT);

        auto &effects = catalog[slot].effects;
        auto  changed = effects.values;
        bool  has_moved{};
        for (std::size_t i{}; i < changed.processors.size(); ++i)
        {
            for (auto &&knob : find_knobs(effects.types[i], effects.values.processors[i]))
            {
                if (knob.name == test.knob)
                {
                    changed.processors[i][knob.value] *= test.factor;
                    has_moved                          = true;
                }
            }
        }

        ASSERT_TRUE(has_moved);

        // Returns how sharply the held sine bends at most once it has settled, which a click makes much sharper.
        auto play_note = [&](bool has_change)
        {
            constexpr std::size_t PART_FRAMES = 1024;
            m_effect->prepare(44100.0, {.preset = slot});

            auto change = [&](std::size_t i)
            {
                if (has_change && i == 100)
                {
                    m_effect->set({.preset = slot, .preset_values = clean_values(effects, changed)});
                }
            };
            auto output = play_sine(*m_effect, 200, PART_FRAMES, 220.0, change);

            return sharpest_bend(std::span{output}.subspan(PART_FRAMES * 90));
        };

        EXPECT_LT(play_note(true), play_note(false) * 3.0f);
    }
}

// Pitch and the diffusor start without any sound in them, which used to be heard as a gap.
TEST_F(EffectTest, TurnsEffectsOnWithoutAGap)
{
    EffectSettings pitch{.rack = {.has_pitch = true, .semitones = 5.0f}};
    EffectSettings diffusor{.rack = {.has_diffusor = true, .diffusor_mix = 1.0f}};
    for (auto &&settings : {pitch, diffusor})
    {
        SCOPED_TRACE(settings.rack.has_pitch);
        m_effect->prepare(44100.0, {});

        constexpr std::size_t PART_FRAMES = 1024;
        auto                  change      = [&](std::size_t i)
        {
            if (i == 40)
            {
                m_effect->set(settings);
            }
        };
        auto output = play_sine(*m_effect, 60, PART_FRAMES, 220.0, change);
        for (std::size_t i = 38; i < 60; ++i)
        {
            EXPECT_GT(peak(std::span{output}.subspan(i * PART_FRAMES, PART_FRAMES)), 0.15f) << i;
        }
    }
}

// An effect that's only off for a moment remembers input that starts in the middle of a sound, which shouldn't be heard as a jump.
TEST_F(EffectTest, TurnsEffectsOffAndOnWithoutClicks)
{
    EffectSettings chorus{.rack = {.has_chorus = true, .chorus_mix = 1.0f}};
    EffectSettings diffusor{.rack = {.has_diffusor = true, .diffusor_mix = 1.0f}};
    for (auto &&settings : {chorus, diffusor})
    {
        SCOPED_TRACE(settings.rack.has_chorus);

        auto play_note = [&](bool turns_off)
        {
            m_effect->prepare(44100.0, settings);

            constexpr std::size_t PART_FRAMES = 1024;
            auto                  change      = [&](std::size_t i)
            {
                if (turns_off && (i == 40 || i == 41))
                {
                    m_effect->set(i == 40 ? EffectSettings{} : settings);
                }
            };
            auto output = play_sine(*m_effect, 80, PART_FRAMES, 220.0, change);

            return sharpest_bend(std::span{output}.subspan(PART_FRAMES * 30));
        };
        EXPECT_LT(play_note(true), play_note(false) * 8.0f);
    }
}

// Turning it off and on again shouldn't bring back sound from before a stop.
TEST_F(EffectTest, TurnsEffectsOnWithoutOldSound)
{
    EffectSettings settings{.rack = {.has_diffusor = true, .diffusor_mix = 1.0f}};
    m_effect->prepare(44100.0, settings);
    run(make_tone(22050, 22050, 0.25f, 440.0));
    m_effect->clear();
    m_effect->set({});
    run(make_silence(512));
    m_effect->set(settings);
    EXPECT_EQ(peak(run(make_silence(22050))[0]), 0.0f);
}

// It used to depend a bit on the size that the last export had.
TEST_F(EffectTest, ReverbDoesNotDependOnTheLastSize)
{
    auto play = [&](float size)
    {
        m_effect->prepare(44100.0, {.rack = {.has_reverb = true, .reverb_size = size, .reverb_decay = 0.8f, .reverb_mix = 1.0f}});

        return run(make_tone(22050, 11025, 0.25f, 440.0))[0];
    };

    auto expected = play(100.0f);
    play(300.0f);
    EXPECT_TRUE(play(100.0f) == expected);
}

// Effects used to fade in at the start of playback, so the first sound was too quiet after a stop and not changed at all in an export.
TEST_F(EffectTest, EffectsAreThereFromTheStart)
{
    // The loudest sample in the first 2 ms of a sine.
    auto play_start = [&](const EffectSettings &settings, double hertz, bool has_stopped)
    {
        m_effect->prepare(44100.0, settings);
        if (has_stopped)
        {
            run(make_tone(22050, 22050, 0.25f, 440.0));
            m_effect->clear();
        }

        auto output = run(make_tone(22050, 22050, 0.25f, hertz))[0];

        return peak(std::span{output}.subspan((std::size_t)m_effect->latency(), 88));
    };

    for (auto &&has_stopped : {false, true})
    {
        EffectSettings open_filter{.rack = {.has_filter = true, .cutoff_hertz = 10000.0f}};
        EXPECT_GT(play_start(open_filter, 1000.0, has_stopped), 0.24f) << has_stopped;

        EffectSettings closed_filter{.rack = {.has_filter = true, .cutoff_hertz = 100.0f}};
        EXPECT_LT(play_start(closed_filter, 5000.0, has_stopped), 0.02f) << has_stopped;

        // With only the echoes in the mix, nothing is heard before the first one.
        EffectSettings only_echoes{.delay = {.mode = DelayMode::Standard, .mix = 1.0f}};
        EXPECT_EQ(play_start(only_echoes, 1000.0, has_stopped), 0.0f) << has_stopped;
    }
}

// It used to go on holding samples from where it stopped, so the same sound came out a bit different every time.
TEST_F(EffectTest, DelayAtALowRateRepeatsExactly)
{
    m_effect->prepare(44100.0, {.delay = {.mode = DelayMode::Standard, .time_milliseconds = 100.0f, .sample_rate = 4000.0f}});

    auto play_after = [&](std::size_t frame_count)
    {
        run(make_tone(frame_count, frame_count, 0.25f, 500.0));
        m_effect->clear();

        return run(make_tone(22050, 11025, 0.25f, 700.0))[0];
    };
    EXPECT_TRUE(play_after(512 * 40) == play_after(512 * 43));
}

// A long delay holds a lot of sound, which shouldn't add up when it has to fit into a short one.
TEST_F(EffectTest, ShorterReverbIsNotLouder)
{
    EffectSettings settings{.rack = {.has_reverb = true, .reverb_size = 1000.0f, .reverb_decay = 0.95f, .reverb_mix = 1.0f}};
    m_effect->prepare(44100.0, settings);
    auto level = peak(run(make_tone(4 * 44100, 4 * 44100, 0.9f, 220.0))[0]);

    settings.rack.reverb_size = 20.0f;
    m_effect->set(settings);
    EXPECT_LT(peak(run(make_silence(22050))[0]), level * 1.1f);
}

// Distortion adds harmonics above the note, so a filter before it leaves more of them than one after it.
TEST_F(EffectTest, RunsEffectsInTheirOrder)
{
    auto input = make_tone(44100, 44100, 0.5f, 300.0);

    // How loud the distortion's third harmonic is.
    auto harmonic = [&](EffectStep first, EffectStep second)
    {
        EffectSettings settings{
            .rack = {
                .has_distortion = true,
                .drive_decibels = 24.0f,
                .distortion_mix = 1.0f,
                .has_filter     = true,
                .cutoff_hertz   = 300.0f,
                .filter_slope   = Slope::Db24
            }
        };

        auto first_place  = std::ranges::find(settings.order, first);
        auto second_place = std::ranges::find(settings.order, second);
        if (first_place > second_place)
        {
            std::iter_swap(first_place, second_place);
        }

        m_effect->prepare(44100.0, settings);
        auto                 output = run(input)[0];
        std::complex<double> sum{};
        for (std::size_t i = 22050; i < 44100; ++i)
        {
            sum += (double)output[i] * std::polar(1.0, -(double)i * 2.0 * std::numbers::pi * 900.0 / 44100.0);
        }

        return std::abs(sum) * 2.0 / 22050.0;
    };

    EXPECT_GT(harmonic(EffectStep::Filter, EffectStep::Distortion), harmonic(EffectStep::Distortion, EffectStep::Filter) * 10.0);
}

// The echo starts before the delay moves, and has to keep going after it.
TEST_F(EffectTest, KeepsEchoesWhenTheOrderChanges)
{
    EffectSettings settings{.preset = 0, .delay = {.mode = DelayMode::Standard, .time_milliseconds = 500.0f, .feedback = 0.5f}};
    m_effect->prepare(44100.0, settings);

    auto input = make_silence(11025);
    std::fill_n(input[0].begin(), 2000, 0.5f);
    run(input);
    std::ranges::fill(input[0], 0.0f);
    std::ranges::rotate(settings.order, settings.order.end() - 1);
    ASSERT_EQ(settings.order.front(), EffectStep::Delay);
    m_effect->set(settings);
    run(input);
    EXPECT_GT(peak(run(input)[0]), 0.2f);
}

TEST_F(EffectTest, ChangesOrderWithoutClicks)
{
    // Louder and wetter effects would hide a click behind their own sound.
    EffectSettings settings{
        .preset = 0,
        .delay  = {.mode = DelayMode::Standard, .time_milliseconds = 200.0f, .feedback = 0.3f},
        .rack =
            {.has_reverb    = true,
             .reverb_decay  = 0.5f,
             .reverb_mix    = 0.3f,
             .has_filter    = true,
             .cutoff_hertz  = 500.0f,
             .has_tremolo   = true,
             .tremolo_depth = 0.5f,
             .has_diffusor  = true,
             .diffusor_mix  = 0.5f},
        .quality = {.is_on = true, .rate = SoundRate::Khz22, .bits = 16}
    };
    m_effect->prepare(44100.0, settings);

    Random random{};
    auto   change = [&](std::size_t)
    {
        for (std::size_t j{}; j < settings.order.size(); ++j)
        {
            std::swap(settings.order[j], settings.order[random.next(j, settings.order.size() - 1)]);
        }

        m_effect->set(settings);
    };

    // The sine itself moves by up to 0.004 per sample.
    EXPECT_LT(largest_step(play_sine(*m_effect, 150, 3000, 110.0, change)), 0.03f);
}

TEST_F(EffectTest, SeedDecidesTheRandomParts)
{
    auto   input = make_silence(44100);
    Random random{};
    for (auto &&channel : input)
    {
        for (auto &&sample : channel)
        {
            sample = random.next(-0.25f, 0.25f);
        }
    }

    auto render = [&](EffectSettings settings, std::uint32_t seed)
    {
        settings.seed = seed;
        m_effect->prepare(44100.0, settings);

        return run(input);
    };

    std::size_t random_presets{};
    for (std::size_t i{}; i < KNOWN_PRESETS.size(); ++i)
    {
        EffectSettings settings{.preset = i};
        auto           first = render(settings, 1);
        EXPECT_EQ(first, render(settings, 1)) << KNOWN_PRESETS[i].name;
        random_presets += first != render(settings, 2) ? 1 : 0;
    }

    EXPECT_GT(random_presets, 10);

    for (auto &&codec : {VoiceCodec::Celt, VoiceCodec::Speex})
    {
        if (codec == VoiceCodec::Speex && is_missing(GARRYS_MOD_APP_ID))
        {
            continue;
        }

        EffectSettings settings{.voice = {.is_on = true, .codec = codec, .packet_loss = 0.3f}};
        auto           first = render(settings, 1);
        EXPECT_EQ(first, render(settings, 1)) << (std::int32_t)codec;
        EXPECT_NE(first, render(settings, 2)) << (std::int32_t)codec;

        // A stop starts the random parts over too, so playing the same thing again loses the same packets. Speex used to remember some of the old
        // sound.
        render(settings, 1);
        m_effect->clear();
        EXPECT_EQ(first, run(input)) << (std::int32_t)codec;
    }
}

// The first few blocks after a stop used to play with the settings from before it.
TEST_F(EffectTest, StartsWithNewSettingsAfterAStop)
{
    auto input = make_tone(22050, 22050, 0.25f, 440.0);
    auto order = DEFAULT_EFFECT_ORDER;
    std::ranges::reverse(order);

    EffectSettings loud{.preset = 1, .rack = {.has_distortion = true, .drive_decibels = 12.0f, .distortion_mix = 1.0f}};
    auto           reordered = loud;
    reordered.order          = order;
    auto low_quality         = loud;
    low_quality.quality      = {.is_on = true, .rate = SoundRate::Khz11, .bits = 8};
    auto spoken              = loud;
    spoken.voice             = {.is_on = true};
    auto placed              = loud;
    placed.position          = SoundPosition{.distance = 120.0f};
    std::array all{loud, EffectSettings{}, reordered, low_quality, spoken, placed};
    for (std::size_t i{}; i < all.size(); ++i)
    {
        auto &next = all[(i + 1) % all.size()];
        m_effect->prepare(44100.0, next);
        auto expected = run(input);

        m_effect->prepare(44100.0, all[i]);
        run(input);
        m_effect->set(next);
        m_effect->clear();
        EXPECT_EQ(run(input), expected) << i;
    }
}

// Two reverbs take all of the engine's delays, so one more would crash it. The rack's filters share an engine with the delay. The filter's type and
// slope stay for a while, since the steepest ones need the most room when they fade into each other.
TEST_F(EffectTest, ChangesEveryRackKnobAtOnce)
{
    m_effect->prepare(44100.0, {});

    StereoAudio input{std::vector<float>(1500, 0.25f), std::vector<float>(1500, -0.25f)};
    Random      random{};
    auto        knob = [&random] { return random.next(0.0f, 1.0f); };
    for (std::size_t i{}; i < 2000; ++i)
    {
        EffectSettings settings{.preset = i % KNOWN_PRESETS.size()};
        settings.rack = {
            .has_distortion       = knob() > 0.2f,
            .drive_decibels       = knob() * 48.0f,
            .distortion_mix       = knob(),
            .has_pitch            = knob() > 0.2f,
            .semitones            = knob() * 36.0f - 18.0f,
            .slice_milliseconds   = 50.0f + knob() * 250.0f,
            .has_chorus           = knob() > 0.2f,
            .chorus_rate          = 0.1f + knob() * 7.9f,
            .chorus_mix           = knob(),
            .has_reverb           = knob() > 0.2f,
            .reverb_size          = 20.0f + knob() * 280.0f,
            .reverb_decay         = knob() * 0.97f,
            .reverb_tone          = 1000.0f + knob() * 15000.0f,
            .reverb_mix           = knob(),
            .has_gate             = knob() > 0.2f,
            .gate_decibels        = knob() * -50.0f,
            .attack_milliseconds  = 1.0f + knob() * 199.0f,
            .release_milliseconds = 10.0f + knob() * 990.0f,
            .has_filter           = knob() > 0.2f,
            .filter_kind          = (FilterKind)(i / 40 % 3),
            .cutoff_hertz         = 50.0f + knob() * 15950.0f,
            .filter_slope         = (Slope)(i / 10 % 4),
            .has_tremolo          = knob() > 0.2f,
            .tremolo_waveform     = (Waveform)(i / 4 % 4),
            .tremolo_rate         = 0.1f + knob() * 19.9f,
            .tremolo_depth        = knob(),
            .has_diffusor         = knob() > 0.2f,
            .diffusor_size        = 0.05f + knob() * 0.95f,
            .diffusor_mix         = knob(),
        };
        settings.position             = SoundPosition{.degrees = 0.0f, .distance = knob() * 3600.0f, .decibels = 60.0f + knob() * 80.0f};
        settings.delay.mode           = knob() > 0.1f ? DelayMode::Standard : DelayMode::Off;
        settings.delay.filter         = (DelayFilter)(i / 120 % 4);
        settings.delay.tone_hertz     = 200.0f + knob() * 15000.0f;
        settings.delay.diffusion      = knob();
        settings.delay.chorus         = knob();
        settings.delay.drive_decibels = knob() * 40.0f;
        for (std::size_t j{}; j < settings.order.size(); ++j)
        {
            std::swap(settings.order[j], settings.order[random.next(j, settings.order.size() - 1)]);
        }

        m_effect->set(settings);
        auto output = run(input);
        ASSERT_TRUE(std::ranges::all_of(output | std::views::join, [](float sample) { return std::isfinite(sample); }));
    }
}

TEST_F(EffectTest, BrokenInputOnlyLastsAsLongAsItPlays)
{
    // The delay would keep it forever.
    EffectSettings settings{.delay = {.mode = DelayMode::Standard, .time_milliseconds = 50.0f, .feedback = 0.9f}};
    auto           play = [&](float broken)
    {
        constexpr std::size_t FRAME_COUNT = 30000;

        m_effect->prepare(44100.0, settings);

        StereoAudio input{std::vector<float>(FRAME_COUNT, 0.25f), std::vector<float>(FRAME_COUNT, 0.25f)};
        std::fill_n(input[0].begin() + 5000, 100, broken);

        return run(input);
    };

    auto silent = play(0.0f);
    EXPECT_GT(peak(silent[0]), 0.1f);

    constexpr auto INFINITE = std::numeric_limits<float>::infinity();
    for (auto &&broken : {std::numeric_limits<float>::quiet_NaN(), INFINITE, -INFINITE})
    {
        EXPECT_EQ(play(broken), silent) << broken;
    }
}

// The engine crashes when it runs out of delays and filters, and a fade needs them for both presets at once.
TEST_F(EffectTest, SwitchesEveryPresetWithDelays)
{
    m_effect->prepare(44100.0, {});

    StereoAudio input{std::vector<float>(3000, 0.25f), std::vector<float>(3000, -0.25f)};
    for (std::size_t i{}; i < KNOWN_PRESETS.size(); ++i)
    {
        for (std::size_t j{}; j < KNOWN_PRESETS.size(); ++j)
        {
            m_effect->set(
                {.preset = j % 2 == 0 ? i : j,
                 .delay  = {
                     .mode              = i % 2 == 0 ? DelayMode::Standard : DelayMode::PingPong,
                     .time_milliseconds = 1.0f + (float)(j % 100) * 10.0f,
                     .feedback          = 0.95f,
                     .filter            = (DelayFilter)(j % 4),
                     .tone_hertz        = 200.0f + (float)j * 200.0f,
                     .pan               = i % 3 == 0 ? 1.0f : -1.0f
                 }}
            );
            auto output = run(input);
            ASSERT_TRUE(std::ranges::all_of(output | std::views::join, [](float sample) { return std::isfinite(sample); }));
        }
    }
}

} // namespace
