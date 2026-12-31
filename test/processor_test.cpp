// These run the real engine, so they skip if neither Team Fortress 2 nor the Source SDK is installed.

#include "effect/catalog.hpp"
#include "effect/effect.hpp"
#include "effect/effect_order.hpp"
#include "effect/preset_values.hpp"
#include "effect/presets.hpp"
#include "engine/engine.hpp"
#include "engine/steam.hpp"
#include "helpers.hpp"
#include "plugin/parameters.hpp"
#include "plugin/processor.hpp"
#include "utility.hpp"

#include <base/source/fstreamer.h>
#include <gtest/gtest.h>
#include <pluginterfaces/base/fplatform.h>
#include <pluginterfaces/base/ftypes.h>
#include <pluginterfaces/base/funknown.h>
#include <pluginterfaces/base/funknownimpl.h>
#include <pluginterfaces/base/smartpointer.h>
#include <pluginterfaces/vst/ivstaudioprocessor.h>
#include <pluginterfaces/vst/ivstmessage.h>
#include <pluginterfaces/vst/ivstprocesscontext.h>
#include <public.sdk/source/common/memorystream.h>
#include <public.sdk/source/vst/hosting/hostclasses.h>
#include <public.sdk/source/vst/hosting/parameterchanges.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// clang-format off
#include <Windows.h>
// clang-format on

using namespace source_dsp;
using namespace Steinberg;

namespace
{

constexpr std::size_t FRAME_COUNT = 48000;

void load(Processor &processor, const PluginState &state)
{
    auto stream = owned(new MemoryStream{});
    EXPECT_TRUE(write_state(stream, state));
    stream->seek(0, IBStream::kIBSeekSet, nullptr);
    EXPECT_EQ(processor.setState(stream), kResultOk);
}

auto save(Processor &processor)
{
    auto stream = owned(new MemoryStream{});
    EXPECT_EQ(processor.getState(stream), kResultOk);
    stream->seek(0, IBStream::kIBSeekSet, nullptr);

    return read_state(stream);
}

// One second of a sine at a quarter of full scale.
auto make_sine() noexcept
{
    auto audio = make_silence(FRAME_COUNT);
    for (std::size_t i{}; i < FRAME_COUNT; ++i)
    {
        audio[0][i] = audio[1][i] = 0.25f * (float)std::sin((double)i * 0.05);
    }

    return audio;
}

// Runs the plugin like a host.
class Player
{
public:
    explicit Player(const ParameterValues &values, double sample_rate = 48000.0, int32 mode = Vst::kRealtime, FUnknown *host = nullptr)
    {
        EXPECT_EQ(m_processor->initialize(host), kResultOk);
        load(*m_processor, {.values = values, .preset = {}});

        Vst::ProcessSetup setup{.processMode = mode, .symbolicSampleSize = Vst::kSample32, .maxSamplesPerBlock = 1024, .sampleRate = sample_rate};
        EXPECT_EQ(m_processor->setupProcessing(setup), kResultOk);
        EXPECT_EQ(m_processor->setActive(true), kResultOk);
    }

    ~Player()
    {
        m_processor->setActive(false);
        m_processor->terminate();
    }

    Player(const Player &)             = delete;
    Player &operator= (const Player &) = delete;

    auto &processor() noexcept { return *m_processor; }

    // Processes in place, like many hosts. Pass `data` to add a tempo or parameter changes.
    void play(StereoAudio &audio, std::size_t start, std::size_t frame_count, Vst::ProcessData data = {})
    {
        std::array           channels{audio[0].data() + start, audio[1].data() + start};
        Vst::AudioBusBuffers bus{};
        bus.numChannels      = 2;
        bus.channelBuffers32 = channels.data();

        data.numSamples = (int32)frame_count;
        data.numInputs  = 1;
        data.numOutputs = 1;
        data.inputs     = &bus;
        data.outputs    = &bus;
        EXPECT_EQ(m_processor->process(data), kResultOk);
    }

    // Plays all of it, and returns what comes out.
    auto play(StereoAudio audio)
    {
        for (std::size_t i{}; i < audio[0].size(); i += PART_FRAMES)
        {
            play(audio, i, std::min(PART_FRAMES, audio[0].size() - i));
        }

        return audio;
    }

private:
    static constexpr std::size_t PART_FRAMES = 1000;

    IPtr<Processor> m_processor = owned(new Processor{});
};

// Plays a project and saves it again. This is much faster than a DAW, so it has to wait for Half-Life's helper like an export does.
auto play_offline(const PluginState &state)
{
    Player player{default_values(), 48000.0, Vst::kOffline};
    load(player.processor(), state);

    auto audio = player.play(make_sine());

    return std::pair{audio, save(player.processor())};
}

class ProcessorTest : public testing::Test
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
    }
};

// Returns the slot of the first preset that `is_wanted` returns true for, or `PRESET_SLOT_COUNT`.
template <class Predicate>
auto find_slot(const Catalog &catalog, Predicate is_wanted)
{
    std::size_t slot = 1;
    while (slot < PRESET_SLOT_COUNT && !is_wanted(catalog[slot]))
    {
        ++slot;
    }

    return slot;
}

// Runs a sine through the plugin and returns the largest difference from the input, late by the reported latency and `delay`, and times `gain`.
auto largest_error(const ParameterValues &values, float gain, std::size_t delay = 0)
{
    auto input = make_sine();
    std::ranges::transform(input[1], input[1].begin(), std::negate{});

    Player player{values};
    auto   audio = player.play(input);

    auto latency = (std::size_t)player.processor().getLatencySamples() + delay;
    EXPECT_LT(latency + 16000, FRAME_COUNT);

    float error{};
    for (std::size_t i = 8000; i + latency + 8000 < FRAME_COUNT; ++i)
    {
        for (std::size_t j{}; j < 2; ++j)
        {
            error = std::max(error, std::abs(audio[j][i + latency] - input[j][i] * gain));
        }
    }

    return error;
}

TEST(ParametersTest, PlacesTurnIntoAnOrder)
{
    std::array<double, EFFECT_STEP_COUNT> places{};
    auto                                  set_place = [&](EffectStep step, double place) noexcept
    { places[(std::size_t)step] = to_normalized(Parameter::QualityPlace + (std::size_t)step, place); };
    for (std::size_t i{}; i < EFFECT_STEP_COUNT; ++i)
    {
        set_place(DEFAULT_EFFECT_ORDER[i], (double)(i + 1));
    }

    EXPECT_EQ(effect_order(places), DEFAULT_EFFECT_ORDER);

    set_place(EffectStep::Quality, 12.0);
    set_place(EffectStep::Delay, 1.0);
    auto swapped = DEFAULT_EFFECT_ORDER;
    std::swap(swapped.front(), swapped.back());
    EXPECT_EQ(effect_order(places), swapped);

    // Two in the same place keep their default order, and nothing goes missing.
    set_place(EffectStep::Quality, 1.0);
    auto order = effect_order(places);
    EXPECT_EQ(order[0], EffectStep::Quality);
    EXPECT_EQ(order[1], EffectStep::Delay);
    std::ranges::sort(order);
    EXPECT_EQ(order, DEFAULT_EFFECT_ORDER);
}

} // namespace

// Preset "None" passes sound through the engine, so any misalignment of dry and wet shows up as a level change.
TEST_F(ProcessorTest, AlignsDryAndWet)
{
    auto values = default_values();
    for (auto &&mix : {0.0, 0.5, 1.0})
    {
        values[Parameter::Mix] = mix;
        EXPECT_LT(largest_error(values, 1.0f), 0.001f) << mix;
    }

    values[Parameter::OutputGain] = to_normalized(Parameter::OutputGain, -6.0);
    EXPECT_LT(largest_error(values, 0.501187f), 0.001f);

    values[Parameter::PresetIndex] = 0.5;
    values[Parameter::Bypass]      = 1.0;
    EXPECT_LT(largest_error(values, 1.0f), 0.001f);
}

// An older version could save these, and they would turn everything into NaN.
TEST_F(ProcessorTest, ReplacesBrokenValues)
{
    auto values                   = default_values();
    values[Parameter::InputGain]  = std::numeric_limits<double>::quiet_NaN();
    values[Parameter::OutputGain] = std::numeric_limits<double>::infinity();

    Player player{values};
    auto   state = save(player.processor());
    ASSERT_TRUE(state);
    EXPECT_EQ(state->values, default_values());

    // The same from the host.
    auto                  audio = make_sine();
    Vst::ParameterChanges changes{};
    Vst::ProcessData      data{};
    int32                 index{};
    changes.addParameterData(Parameter::OutputGain, index)->addPoint(0, std::numeric_limits<double>::quiet_NaN(), index);
    data.inputParameterChanges = &changes;
    player.play(audio, 0, 1000, data);
    EXPECT_TRUE(std::ranges::all_of(player.play(audio)[0], [](float sample) { return std::isfinite(sample); }));
}

// Less than one step of the engine's 16 bits used to turn into silence.
TEST_F(ProcessorTest, KeepsQuietSounds)
{
    constexpr auto STEP = 1.0f / 32768.0f;
    Player         player{default_values()};
    auto           audio = player.play({std::vector<float>(FRAME_COUNT, 0.8f * STEP), std::vector<float>(FRAME_COUNT, -0.8f * STEP)});
    EXPECT_NEAR(audio[0][FRAME_COUNT / 2], STEP, STEP * 0.1f);
    EXPECT_NEAR(audio[1][FRAME_COUNT / 2], -STEP, STEP * 0.1f);
}

// Low sample rates need filters that make the sound late, so the dry sound has to wait for them.
TEST_F(ProcessorTest, AlignsDryAndLowQuality)
{
    auto values                    = default_values();
    values[Parameter::QualityOn]   = 1.0;
    values[Parameter::QualityBits] = 1.0;
    for (auto &&mix : {0.0, 0.5, 1.0})
    {
        values[Parameter::Mix] = mix;
        for (auto &&[rate, delay] : {std::pair<double, std::size_t>{0.0, 101}, {0.5, 101}, {1.0, 0}})
        {
            values[Parameter::QualityRate] = rate;

            // The filters' 93 samples at 44.1 kHz are 101.2 at 48 kHz, which gives an error of 0.003. A whole sample off would be at least 0.009.
            EXPECT_LT(largest_error(values, 1.0f, delay), 0.004f) << mix << " " << rate;
        }
    }
}

// The host moves the track by the reported latency, so it has to cover the codec's packets, even while bypassed.
TEST_F(ProcessorTest, AlignsDryAndVoice)
{
    auto values                = default_values();
    values[Parameter::Mix]     = 0.0;
    values[Parameter::VoiceOn] = 1.0;
    for (auto &&codec : {0.0, 1.0})
    {
        values[Parameter::VoiceCodecType] = codec;
        for (auto &&bypass : {0.0, 1.0})
        {
            values[Parameter::Bypass] = bypass;
            EXPECT_LT(largest_error(values, 1.0f), 0.001f) << codec << " " << bypass;
        }
    }
}

// The first echo comes after everything that's compared here, so only the input is heard.
TEST_F(ProcessorTest, DelayKeepsTheInputsLevel)
{
    auto values                  = default_values();
    values[Parameter::DelayType] = 0.5;
    values[Parameter::DelayTime] = 1.0;
    EXPECT_LT(largest_error(values, 1.0f), 0.001f);

    for (auto &&[mix, gain] : {std::pair{0.0, 1.0f}, {0.5, 1.0f}, {0.75, 0.5f}, {1.0, 0.0f}})
    {
        values[Parameter::DelayMix] = mix;
        EXPECT_LT(largest_error(values, gain), 0.001f) << mix;
    }
}

// Three steps at 150 BPM are 300 ms. At a quarter of the mix, echoes are half as loud as the input.
TEST_F(ProcessorTest, FollowsTheTempo)
{
    auto values                        = default_values();
    values[Parameter::DelayMix]        = 0.25;
    values[Parameter::DelayType]       = 0.5;
    values[Parameter::DelayFilterType] = 0.0;
    values[Parameter::DelaySync]       = 1.0;
    values[Parameter::DelaySteps]      = to_normalized(Parameter::DelaySteps, 3.0 * TICKS_PER_STEP);

    Player player{values, 44100.0};
    auto   audio = make_silence(44100);
    audio[0][0] = audio[1][0] = 0.5f;

    Vst::ProcessContext context{};
    context.state = Vst::ProcessContext::kTempoValid;
    context.tempo = 150.0;
    for (std::size_t i{}; i < 44100; i += 1050)
    {
        Vst::ProcessData data{};
        data.processContext = &context;
        player.play(audio, i, 1050, data);
    }

    auto input = audio[0].begin() + (std::ptrdiff_t)player.processor().getLatencySamples();
    auto echo  = std::max_element(input + 1, audio[0].end());
    EXPECT_NEAR(*input, 0.5f, 0.001f);
    EXPECT_NEAR(*echo, 0.25f, 0.001f);
    EXPECT_EQ(echo - input, 13230);
}

// Turning processing off and on has to fade out the echoes and reverb, which keep ringing without it. After a longer break, they're gone right away.
TEST_F(ProcessorTest, StoppingCutsTheTail)
{
    // Every part that holds on to sound.
    auto values                    = default_values();
    values[Parameter::PresetIndex] = to_normalized(Parameter::PresetIndex, 1.0);
    values[Parameter::DelayType]   = 0.5;
    for (auto &&parameter :
         {Parameter::QualityOn,
          Parameter::VoiceOn,
          Parameter::DistortionOn,
          Parameter::PitchOn,
          Parameter::FilterOn,
          Parameter::ChorusOn,
          Parameter::TremoloOn,
          Parameter::DiffuseOn,
          Parameter::ReverbOn})
    {
        values[parameter] = 1.0;
    }

    struct Tail
    {
        // In the first 10 ms, while it fades.
        float loudest_start{};

        float loudest_rest{};
        float largest_step{};
    };

    // Measures the half second after the stop. With buffers shorter than the fade, it stops again in the middle of it.
    auto tail = [&](std::size_t buffer_frames, bool is_stopped, std::chrono::milliseconds length = {})
    {
        Player player{values};
        auto  &processor = player.processor();
        processor.setProcessing(true);

        Tail                 result{};
        std::array<float, 2> previous{};
        for (std::size_t i{}; i < 48; ++i)
        {
            if (i == 24 && is_stopped)
            {
                processor.setProcessing(false);
                std::this_thread::sleep_for(length);
                processor.setProcessing(true);
            }

            auto audio = make_silence(1000);
            for (std::size_t j{}; j < 1000 && i < 24; ++j)
            {
                audio[0][j] = audio[1][j] = 0.5f * (float)std::sin((double)(i * 1000 + j) * 0.05);
            }

            for (std::size_t j{}; j < 1000; j += buffer_frames)
            {
                if (i == 24 && j == buffer_frames && is_stopped)
                {
                    processor.setProcessing(false);
                    processor.setProcessing(true);
                }

                player.play(audio, j, std::min(buffer_frames, 1000 - j));
            }

            for (std::size_t j{}; j < 1000 && i >= 24; ++j)
            {
                for (std::size_t k{}; k < 2; ++k)
                {
                    auto &loudest       = i == 24 && j < 480 ? result.loudest_start : result.loudest_rest;
                    loudest             = std::max(loudest, std::abs(audio[k][j]));
                    result.largest_step = std::max(result.largest_step, std::abs(audio[k][j] - previous[k]));
                    previous[k]         = audio[k][j];
                }
            }

            previous = {audio[0].back(), audio[1].back()};
        }

        return result;
    };
    for (auto &&buffer_frames : {(std::size_t)1000, (std::size_t)100})
    {
        SCOPED_TRACE(buffer_frames);

        auto ringing = tail(buffer_frames, false);
        auto stopped = tail(buffer_frames, true);
        auto resumed = tail(buffer_frames, true, std::chrono::milliseconds{100});
        EXPECT_GT(ringing.loudest_rest, 0.1f);
        EXPECT_GT(stopped.loudest_start, 0.05f);
        EXPECT_LT(stopped.loudest_rest, 0.001f);
        EXPECT_LT(stopped.largest_step, ringing.largest_step * 1.05f);
        EXPECT_LT(resumed.loudest_start, 0.001f);
        EXPECT_LT(resumed.loudest_rest, 0.001f);
    }
}

// The fade of the old sound used to swallow the start of a note right after the stop, and the rest of the note cut in with a click.
TEST_F(ProcessorTest, StartsANoteRightAfterAStop)
{
    auto values                   = default_values();
    values[Parameter::FilterOn]   = 1.0;
    values[Parameter::DiffuseOn]  = 1.0;
    values[Parameter::ReverbOn]   = 1.0;
    constexpr std::size_t FRAMES  = 1000;
    auto                  note_of = [&](std::size_t buffer_frames, std::chrono::milliseconds stop_length, std::chrono::milliseconds wait_length = {})
    {
        Player player{values};
        auto  &processor = player.processor();
        processor.setProcessing(true);

        std::vector<float> note{};
        for (std::size_t i{}; i < 40; ++i)
        {
            if (i == 20)
            {
                processor.setProcessing(false);
                std::this_thread::sleep_for(stop_length);
                processor.setProcessing(true);
                std::this_thread::sleep_for(wait_length);
            }

            auto audio = make_silence(FRAMES);
            for (std::size_t j{}; j < FRAMES; ++j)
            {
                audio[0][j] = audio[1][j] = 0.5f * (float)std::sin((double)((i % 20) * FRAMES + j) * 0.05);
            }

            for (std::size_t j{}; j < FRAMES; j += buffer_frames)
            {
                player.play(audio, j, std::min(buffer_frames, FRAMES - j));
            }

            if (i >= 20)
            {
                note.append_range(audio[0]);
            }
        }

        return note;
    };

    for (auto &&buffer_frames : {FRAMES, (std::size_t)96})
    {
        SCOPED_TRACE(buffer_frames);

        // Nothing is left to fade after a longer stop, or if the first buffer after it comes late.
        auto note     = note_of(buffer_frames, {});
        auto expected = note_of(buffer_frames, std::chrono::milliseconds{200});
        ASSERT_EQ(note.size(), expected.size());
        EXPECT_GT(std::ranges::max(expected), 0.1f);
        EXPECT_EQ(note_of(buffer_frames, {}, std::chrono::milliseconds{200}), expected);

        // The old sound fades out in the first 10 ms.
        constexpr std::ptrdiff_t FADE_FRAMES = 480;
        EXPECT_TRUE(std::equal(note.begin() + FADE_FRAMES, note.end(), expected.begin() + FADE_FRAMES));
    }
}

// Turns every position knob back and forth, one step per host buffer like automation does.
TEST_F(ProcessorTest, PlacesSoundWithoutClicks)
{
    constexpr std::size_t BUFFER_FRAMES = 256;
    auto                  values        = default_values();
    values[Parameter::Mix]              = 0.0;
    values[Parameter::PositionMode]     = 0.5;

    Player player{values};

    auto audio       = make_silence(FRAME_COUNT * 2);
    auto frame_count = audio[0].size() / BUFFER_FRAMES * BUFFER_FRAMES;
    for (std::size_t i{}; i < frame_count; i += BUFFER_FRAMES)
    {
        // Stay at the right side for the second half.
        auto turn                           = i < frame_count / 2 ? 0.5 + 0.5 * std::sin((double)i * 0.0004) : 0.75;
        values[Parameter::PositionAngle]    = turn;
        values[Parameter::PositionDistance] = i < frame_count / 2 ? turn : 0.0;
        values[Parameter::PositionLoudness] = 1.0 - turn;

        load(player.processor(), {.values = values, .preset = {}});
        for (auto j = i; j < i + BUFFER_FRAMES; ++j)
        {
            audio[0][j] = audio[1][j] = 0.5f * (float)std::sin((double)j * 0.05);
        }

        player.play(audio, i, BUFFER_FRAMES);
    }

    // The sine moves by up to 0.025 per sample, so a click would stand out.
    for (auto &&channel : audio)
    {
        for (std::size_t i = 1; i < frame_count; ++i)
        {
            ASSERT_LT(std::abs(channel[i] - channel[i - 1]), 0.03f) << i;
        }
    }

    // At 90 degrees, only the right side is left.
    std::span left{audio[0].data() + frame_count - 4800, 4800};
    std::span right{audio[1].data() + frame_count - 4800, 4800};
    EXPECT_LT(std::ranges::max(left), 0.001f);
    EXPECT_NEAR(std::ranges::max(right), 0.5f, 0.01f);
}

// Turns the button off while it plays, like a click in the editor does. A close sound only has some of the preset's reverb until then.
TEST_F(ProcessorTest, SwitchesReverbByDistance)
{
    constexpr std::size_t BUFFER_FRAMES = 256;
    constexpr std::size_t SWITCH_FRAME  = BUFFER_FRAMES * 375;
    auto                  tunnel        = std::ranges::find(KNOWN_PRESETS, "Tunnel Large", &KnownPreset::name);
    ASSERT_NE(tunnel, KNOWN_PRESETS.end());

    auto values                     = default_values();
    values[Parameter::PresetIndex]  = to_normalized(Parameter::PresetIndex, (double)(tunnel - KNOWN_PRESETS.begin()));
    values[Parameter::PositionMode] = 1.0;

    Player player{values};
    auto   audio = make_silence(SWITCH_FRAME * 2);

    constexpr auto CLICKS = std::to_array<std::size_t>({24000, SWITCH_FRAME + 24000});
    for (auto &&click : CLICKS)
    {
        audio[0][click] = 0.5f;
        audio[1][click] = 0.5f;
    }

    for (std::size_t i{}; i < audio[0].size(); i += BUFFER_FRAMES)
    {
        Vst::ParameterChanges changes{};
        if (i == SWITCH_FRAME)
        {
            int32 index{};
            changes.addParameterData(Parameter::PositionRoom, index)->addPoint(0, 0.0, index);
        }

        Vst::ProcessData data{};
        data.inputParameterChanges = &changes;
        player.play(audio, i, BUFFER_FRAMES, data);
    }

    // Skips the click itself, which is only heard while the button is on.
    std::array<float, 2> tails{};
    for (std::size_t i{}; i < tails.size(); ++i)
    {
        std::span tail{audio[0].data() + CLICKS[i] + player.processor().getLatencySamples() + 480, 24000};
        for (auto &&sample : tail)
        {
            tails[i] = std::max(tails[i], std::abs(sample));
        }
    }

    // At the starting distance of 120 units, the game's mix is 20% plus a twelfth of the way to 70%.
    ASSERT_GT(tails[1], 0.001f);
    EXPECT_NEAR(tails[0] / tails[1], 0.242f, 0.02f);
}

// A later version can add parameters, so older saves can be shorter.
TEST(ParametersTest, KeepsDefaultsForMissingValues)
{
    auto stream = owned(new MemoryStream{});
    IBStreamer{stream, kLittleEndian}.writeDouble(0.25);
    stream->seek(0, IBStream::kIBSeekSet, nullptr);

    auto expected                   = default_values();
    expected[Parameter::OutputGain] = 0.25;
    auto state                      = read_state(stream);
    ASSERT_TRUE(state);
    EXPECT_EQ(state->values, expected);

    auto empty_stream = owned(new MemoryStream{});
    EXPECT_FALSE(read_state(empty_stream));
}

// Projects from v1.0.1 have the engine's presets under Team Fortress 2.
TEST(ParametersTest, MovesOldPresetsToTheEngine)
{
    auto &engine_preset = KNOWN_PRESETS[6];
    ASSERT_EQ(engine_preset.game, PresetGame::Source);
    auto game_preset = std::ranges::find(KNOWN_PRESETS, PresetGame::TeamFortress2, &KnownPreset::game);
    ASSERT_NE(game_preset, KNOWN_PRESETS.end());

    PluginState old{
        .values = default_values(),
        .preset =
            PresetIdentity{.game = PresetGame::TeamFortress2, .name = std::string{engine_preset.name}, .fingerprint = engine_preset.fingerprint},
        .edits = {
            {.game = PresetGame::TeamFortress2, .fingerprint = engine_preset.fingerprint, .values = {}},
            {.game = PresetGame::TeamFortress2, .fingerprint = game_preset->fingerprint, .values = {}},
        },
    };

    auto stream = owned(new MemoryStream{});
    ASSERT_TRUE(write_state(stream, old));
    stream->seek(0, IBStream::kIBSeekSet, nullptr);

    auto state = read_state(stream);
    ASSERT_TRUE(state);
    ASSERT_TRUE(state->preset);
    EXPECT_EQ(state->preset->game, PresetGame::Source);
    EXPECT_EQ(state->preset->name, engine_preset.name);
    ASSERT_EQ(state->edits.size(), 2u);
    EXPECT_EQ(state->edits[0].game, PresetGame::Source);
    EXPECT_EQ(state->edits[1].game, PresetGame::TeamFortress2);
}

// v1.1.0 and older can't add or move effects, so their projects end before that part.
TEST(ParametersTest, OpensChangesFromOlderVersions)
{
    PluginState state{
        .values = default_values(), .edits = {{.game = PresetGame::Source, .fingerprint = 1}, {.game = PresetGame::HalfLife, .fingerprint = 2}}
    };
    state.edits[0].values.processors[1][2] = 0.5f;
    state.edits[1].values.is_off[0]        = true;

    auto stream = owned(new MemoryStream{});
    ASSERT_TRUE(write_state(stream, state));

    auto added_size = (TSize)(state.edits.size() * sizeof(int32) * (1 + 2 * MAX_PROCESSOR_COUNT));
    auto older      = owned(new MemoryStream{stream->getData(), stream->getSize() - added_size});
    auto opened     = read_state(older);
    ASSERT_TRUE(opened);
    EXPECT_EQ(opened->edits, state.edits);
}

// A newer version can have more games, and this one has to skip their changes without losing the rest.
TEST(ParametersTest, OpensProjectsWithUnknownGames)
{
    constexpr auto UNKNOWN_GAME = (PresetGame)PRESET_GAME_COUNT;
    PluginState    state{
        .values = default_values(),
        .preset = PresetIdentity{.game = UNKNOWN_GAME, .name = "New", .fingerprint = 1},
        .edits  = {
            {.game = PresetGame::Source, .fingerprint = 1},
            {.game = UNKNOWN_GAME, .fingerprint = 2},
            {.game = PresetGame::HalfLife, .fingerprint = 3},
        },
    };
    state.edits[0].values.added[1]         = ProcessorType::Delay;
    state.edits[1].values.added[2]         = ProcessorType::Filter;
    state.edits[2].values.added[3]         = ProcessorType::RoomDelay;
    state.edits[2].values.processors[0][1] = 0.5f;

    auto stream = owned(new MemoryStream{});
    ASSERT_TRUE(write_state(stream, state));
    stream->seek(0, IBStream::kIBSeekSet, nullptr);

    auto opened = read_state(stream);
    ASSERT_TRUE(opened);
    EXPECT_EQ(opened->preset, state.preset);
    state.edits.erase(state.edits.begin() + 1);
    EXPECT_EQ(opened->edits, state.edits);
}

TEST(ParametersTest, KeepsLongNames)
{
    PluginState state{
        .values = default_values(),
        .preset = PresetIdentity{.game = PresetGame::Source, .name = std::string(200, 'a'), .fingerprint = 1},
        .edits  = {{.game = PresetGame::Source, .fingerprint = 1}},
    };

    auto stream = owned(new MemoryStream{});
    ASSERT_TRUE(write_state(stream, state));
    stream->seek(0, IBStream::kIBSeekSet, nullptr);

    auto opened = read_state(stream);
    ASSERT_TRUE(opened);
    ASSERT_TRUE(opened->preset);
    EXPECT_EQ(opened->preset->name, state.preset->name);
    EXPECT_EQ(opened->edits, state.edits);
}

// Every change takes much more memory than it does in the file, so a broken project could use up a lot of it.
TEST(ParametersTest, LimitsHowManyChangesItOpens)
{
    PluginState state{.values = default_values(), .edits{PRESET_SLOT_COUNT + 100, {.game = PresetGame::Source, .fingerprint = 1}}};
    auto        stream = owned(new MemoryStream{});
    ASSERT_TRUE(write_state(stream, state));
    stream->seek(0, IBStream::kIBSeekSet, nullptr);

    auto opened = read_state(stream);
    ASSERT_TRUE(opened);
    EXPECT_EQ(opened->edits.size(), PRESET_SLOT_COUNT);
}

TEST(ParametersTest, OnlyAddsEffectsThatFit)
{
    auto additions = std::make_shared<std::vector<AddableEffect>>();
    additions->emplace_back(ProcessorType::RoomReverb, ProcessorValues{0.05f, 0.85f, 1.0f});
    additions->emplace_back(ProcessorType::RoomDelay, ProcessorValues{0.2f, 0.5f, 1.0f});
    additions->emplace_back(ProcessorType::RoomStereo, ProcessorValues{0.01f});

    EnginePreset preset{.types = {ProcessorType::RoomLowpass}, .limit = 3, .additions = additions};
    preset.values.processors[0][0] = 1.0f;

    auto add = [&](PresetValues &values, std::size_t place, std::size_t addition) noexcept
    {
        values.added[place]      = (*additions)[addition].type;
        values.processors[place] = (*additions)[addition].values;
    };

    // Removing the first one leaves a gap. The next one moves up and keeps its values.
    auto gap = preset.values;
    add(gap, 2, 1);
    gap.is_off[2] = true;
    auto moved    = preset.values;
    add(moved, 1, 1);
    moved.is_off[1] = true;
    EXPECT_EQ(clean_values(preset, gap), moved);

    // If they can be in any order, the others stay where they are.
    preset.can_reorder = true;
    EXPECT_EQ(clean_values(preset, gap), gap);
    preset.can_reorder = false;

    // The third one is over the limit.
    auto full = preset.values;
    add(full, 1, 0);
    add(full, 2, 1);
    auto too_many = full;
    add(too_many, 3, 2);
    EXPECT_EQ(clean_values(preset, too_many), full);

    // This one isn't in the list, like after opening a project with another game's effect.
    auto unknown     = preset.values;
    unknown.added[1] = ProcessorType::MixDelay;
    EXPECT_EQ(clean_values(preset, unknown), preset.values);

    auto twice = preset.values;
    add(twice, 1, 0);
    auto once = twice;
    add(twice, 2, 0);
    EXPECT_EQ(clean_values(preset, twice), twice);
    preset.is_one_of_each = true;
    EXPECT_EQ(clean_values(preset, twice), once);
}

TEST(ParametersTest, KeepsTheOrderOfEffects)
{
    auto additions = std::make_shared<std::vector<AddableEffect>>();
    additions->emplace_back(ProcessorType::Delay);

    EnginePreset preset{.types = {ProcessorType::Filter, ProcessorType::Diffusor}, .limit = 5, .can_reorder = true, .additions = additions};

    auto clean = [&](const ProcessorOrder &order, const std::vector<std::size_t> &added = {})
    {
        auto values = preset.values;
        for (auto &&place : added)
        {
            values.added[place] = ProcessorType::Delay;
        }

        values.order = order;

        return clean_values(preset, values).order;
    };

    EXPECT_EQ(clean({1, 0, 2, 3, 4, 5}), (ProcessorOrder{1, 0, 2, 3, 4, 5}));

    // Places without an effect go back.
    EXPECT_EQ(clean({5, 0, 3, 1, 2, 4}), DEFAULT_PROCESSOR_ORDER);

    // Without the first added one, the second one still runs first.
    EXPECT_EQ(clean({3, 1, 2, 0, 4, 5}, {2, 3}), (ProcessorOrder{3, 1, 2, 0, 4, 5}));
    EXPECT_EQ(clean({3, 1, 2, 0, 4, 5}, {3}), (ProcessorOrder{3, 1, 2, 0, 4, 5}));

    // Damaged projects can have the same place twice, or one that doesn't exist.
    EXPECT_EQ(clean({1, 1, 200, 1, 1, 1}, {2}), (ProcessorOrder{1, 0, 2, 3, 4, 5}));

    // Half-Life's rooms and presets with branches can't change it.
    preset.can_reorder = false;
    EXPECT_EQ(clean({1, 0, 2, 3, 4, 5}), DEFAULT_PROCESSOR_ORDER);
}

TEST(ParametersTest, IgnoresPlacesThatDoNotExist)
{
    PluginState state{.values = default_values(), .edits = {{.game = PresetGame::Source, .fingerprint = 1}}};
    state.edits[0].values.order = {1, 0, 200, 3, 4, 5};

    auto stream = owned(new MemoryStream{});
    ASSERT_TRUE(write_state(stream, state));
    stream->seek(0, IBStream::kIBSeekSet, nullptr);

    auto opened = read_state(stream);
    ASSERT_TRUE(opened);
    EXPECT_EQ(opened->edits[0].values.order, (ProcessorOrder{1, 0, 2, 3, 4, 5}));
}

TEST_F(ProcessorTest, KeepsItsSeed)
{
    auto values                        = default_values();
    values[Parameter::VoiceOn]         = 1.0;
    values[Parameter::VoicePacketLoss] = to_normalized(Parameter::VoicePacketLoss, 30.0);

    // Lost voice packets depend on the seed.
    values[Parameter::Seed] = to_normalized(Parameter::Seed, 123.0);
    Player saved{values};
    auto   project = save(saved.processor());
    ASSERT_TRUE(project);
    Player reopened{project->values};
    EXPECT_EQ(saved.play(make_sine()), reopened.play(make_sine()));

    values[Parameter::Seed] = to_normalized(Parameter::Seed, 124.0);
    Player other{values};
    Player same{project->values};
    EXPECT_NE(same.play(make_sine()), other.play(make_sine()));
}

TEST_F(ProcessorTest, StartsWithRandomSeed)
{
    std::set<double> seeds{};
    for (std::size_t i{}; i < 8; ++i)
    {
        auto processor = owned(new Processor{});
        processor->initialize(nullptr);

        auto state = save(*processor);
        ASSERT_TRUE(state);
        double seed = to_plain(Parameter::Seed, state->values[Parameter::Seed]);
        EXPECT_GE(seed, 1.0);
        EXPECT_LE(seed, 1000.0);
        EXPECT_NEAR(seed, std::round(seed), 0.001);
        seeds.insert(seed);

        // A saved project keeps its own.
        auto values             = default_values();
        values[Parameter::Seed] = to_normalized(Parameter::Seed, 123.0);
        load(*processor, {.values = values});

        auto project = save(*processor);
        ASSERT_TRUE(project);
        EXPECT_EQ(project->values[Parameter::Seed], values[Parameter::Seed]);
        processor->terminate();
    }

    // Some can match, but all 8 matching is practically impossible.
    EXPECT_GT(seeds.size(), 1);
}

TEST_F(ProcessorTest, PlaysAndKeepsChangedPresets)
{
    auto  shared_catalog = Catalog::shared();
    auto &catalog        = *shared_catalog;
    auto  slot           = find_slot(catalog, [](auto &&preset) { return preset.is_available && preset.effects.types[0] == ProcessorType::Delay; });
    ASSERT_LT(slot, PRESET_SLOT_COUNT);
    auto &preset = catalog[slot];
    auto  knobs  = find_knobs(ProcessorType::Delay, preset.effects.values.processors[0]);
    auto  found  = std::ranges::find(knobs, "Volume", &PresetKnob::name);
    ASSERT_NE(found, knobs.end());
    auto &volume = *found;

    // The lowest volume isn't 0, because the engine would play that as 1.
    ASSERT_GT(volume.minimum, 0.0f);
    auto changed                        = preset.effects.values;
    changed.processors[0][volume.value] = volume.minimum;

    auto out_of_range                        = preset.effects.values;
    out_of_range.processors[0][volume.value] = -100.0f;

    auto values                    = default_values();
    values[Parameter::PresetIndex] = to_normalized(Parameter::PresetIndex, (double)slot);

    // The second one is for a preset that isn't in the catalog, so it can't be checked, but it shouldn't get lost.
    PresetEdit  lost{.game = PresetGame::TeamFortress2, .fingerprint = 1, .values = changed};
    PluginState project{
        .values = values,
        .preset = preset.identity,
        .edits  = {{.game = preset.identity.game, .fingerprint = preset.identity.fingerprint, .values = out_of_range}, lost},
    };

    auto play = [&](const PluginState &state, bool is_comparing = false)
    {
        Player player{default_values()};
        load(player.processor(), state);

        auto compare = owned(new Vst::HostMessage{});
        compare->setMessageID(COMPARE_MESSAGE);
        compare->getAttributes()->setFloat(ON_ATTRIBUTE, is_comparing ? 1.0 : 0.0);
        EXPECT_EQ(player.processor().notify(compare), kResultOk);

        auto audio = player.play(make_sine());

        return std::pair{audio, save(player.processor())};
    };

    auto [changed_audio, saved] = play(project);
    ASSERT_TRUE(saved);
    ASSERT_EQ(saved->edits.size(), 2);
    auto *kept = find_edit(saved->edits, preset);
    ASSERT_NE(kept, nullptr);
    EXPECT_EQ(*kept, changed);
    EXPECT_TRUE(std::ranges::contains(saved->edits, lost));

    auto [reopened_audio, saved_again] = play(saved.value());
    ASSERT_TRUE(saved_again);
    EXPECT_EQ(reopened_audio, changed_audio);
    EXPECT_EQ(saved_again->edits.size(), 2);

    // A preset with its own values isn't saved as a changed one.
    project.edits               = {{.game = preset.identity.game, .fingerprint = preset.identity.fingerprint, .values = preset.effects.values}};
    auto [own_audio, own_saved] = play(project);
    ASSERT_TRUE(own_saved);
    EXPECT_TRUE(own_saved->edits.empty());
    EXPECT_NE(own_audio, changed_audio);

    // Comparing plays the preset's own values, and saving at the same time still keeps the changed ones.
    auto [compared_audio, compared_saved] = play(saved.value(), true);
    ASSERT_TRUE(compared_saved);
    EXPECT_EQ(compared_audio, own_audio);
    EXPECT_EQ(compared_saved->edits, saved->edits);

    // Without any of its effects, a preset sounds like no preset at all.
    auto silent = preset.effects.values;
    for (std::size_t i{}; i < silent.is_off.size(); ++i)
    {
        silent.is_off[i] = preset.effects.types[i] != ProcessorType::None;
    }

    auto [none_audio, none_saved]     = play({.values = default_values()});
    project.edits[0].values           = silent;
    auto [silent_audio, silent_saved] = play(project);
    ASSERT_TRUE(silent_saved);
    ASSERT_EQ(silent_saved->edits.size(), 1);
    EXPECT_EQ(silent_saved->edits[0].values, silent);
    EXPECT_EQ(silent_audio, none_audio);
    EXPECT_NE(own_audio, none_audio);

    // The editor sends its changes in a message.
    Player player{own_saved->values};
    auto   message = owned(new Vst::HostMessage{});
    write_preset_message(message, {.slot = slot, .values = out_of_range});
    EXPECT_EQ(player.processor().notify(message), kResultOk);
    auto edited = save(player.processor());
    ASSERT_TRUE(edited);
    ASSERT_EQ(edited->edits.size(), 1);
    EXPECT_EQ(edited->edits[0].values, changed);
}

namespace
{

// Counter-Strike 2's reverbs and Half-Life's rooms play somewhere else, but their changes are checked and saved like all the others.
class OtherEngineTest : public ProcessorTest,
                        public testing::WithParamInterface<std::pair<ProcessorType, std::string_view>>
{};

} // namespace

INSTANTIATE_TEST_SUITE_P(
    ProcessorTest,
    OtherEngineTest,
    testing::Values(std::pair{ProcessorType::MixDelay, "Volume"}, std::pair{ProcessorType::RoomReverb, "Decay"}),
    [](auto &&info) { return info.param.first == ProcessorType::MixDelay ? "CounterStrike2" : "HalfLife"; }
);

TEST_P(OtherEngineTest, PlaysAndKeepsChangedPresets)
{
    auto [type, knob_name] = GetParam();

    auto  shared_catalog = Catalog::shared();
    auto &catalog        = *shared_catalog;
    auto  slot           = find_slot(catalog, [&](auto &&preset) { return preset.effects.types[0] == type; });
    if (slot == PRESET_SLOT_COUNT && is_missing(type == ProcessorType::MixDelay ? COUNTER_STRIKE_2_APP_ID : HALF_LIFE_APP_ID))
    {
        GTEST_SKIP() << "The game isn't installed.";
    }

    ASSERT_LT(slot, PRESET_SLOT_COUNT) << catalog.game_message();

    auto &preset = catalog[slot];
    auto  knobs  = find_knobs(type, preset.effects.values.processors[0]);
    auto  knob   = std::ranges::find(knobs, knob_name, &PresetKnob::name);
    ASSERT_NE(knob, knobs.end());
    auto changed                       = preset.effects.values;
    changed.processors[0][knob->value] = knob->minimum;

    auto values                    = default_values();
    values[Parameter::PresetIndex] = to_normalized(Parameter::PresetIndex, (double)slot);
    PluginState project{.values = values, .preset = preset.identity};
    auto [own_audio, own_saved] = play_offline(project);
    ASSERT_TRUE(own_saved);
    EXPECT_EQ(own_saved->preset, preset.identity);
    EXPECT_TRUE(own_saved->edits.empty());

    project.edits                       = {{.game = preset.identity.game, .fingerprint = preset.identity.fingerprint, .values = changed}};
    auto [changed_audio, changed_saved] = play_offline(project);
    ASSERT_TRUE(changed_saved);
    EXPECT_NE(changed_audio, own_audio);
    EXPECT_EQ(changed_saved->edits, project.edits);

    auto [reopened_audio, reopened_saved] = play_offline(changed_saved.value());
    EXPECT_EQ(reopened_audio, changed_audio);
}

TEST_F(ProcessorTest, PlaysEveryPresetBackwards)
{
    PresetChecker checker{};
    auto          catalog = Catalog::shared();
    std::size_t   count{};
    for (std::size_t slot = 1; slot < PRESET_SLOT_COUNT; ++slot)
    {
        auto &preset = (*catalog)[slot];
        auto  end    = std::ranges::find(preset.effects.types, ProcessorType::None);
        auto  values = preset.effects.values;
        std::reverse(values.order.begin(), values.order.begin() + (end - preset.effects.types.begin()));
        if (!preset.is_available || !preset.effects.can_reorder || values == preset.effects.values)
        {
            continue;
        }

        SCOPED_TRACE(catalog->label(slot));
        ++count;
        EXPECT_EQ(clean_values(preset.effects, values), values);
        EXPECT_EQ(checker.check(*catalog, slot, values), PresetCheck::Works);
    }

    EXPECT_GT(count, 0u);
}

// One preset for each engine, without a delay and with room for another effect.
TEST_F(ProcessorTest, PlaysAndKeepsAddedEffects)
{
    PresetChecker checker{};
    auto          catalog = Catalog::shared();

    std::set<std::vector<AddableEffect> *> engines{};
    for (std::size_t slot = 1; slot < PRESET_SLOT_COUNT; ++slot)
    {
        auto &preset    = (*catalog)[slot];
        bool  has_delay = std::ranges::contains(preset.effects.types, "Delay", effect_name);
        auto  can_add   = [&](auto &&addition) noexcept { return preset.effects.can_add(addition.type); };
        if (!preset.is_available
            || has_delay
            || std::ranges::none_of(*preset.effects.additions, can_add)
            || !engines.emplace(preset.effects.additions.get()).second)
        {
            continue;
        }

        SCOPED_TRACE(catalog->label(slot));

        auto added = preset.effects.values;
        for (auto &&addition : *preset.effects.additions)
        {
            auto changed = preset.effects;
            if (!changed.add(addition.type))
            {
                continue;
            }

            auto &values = changed.values;
            EXPECT_EQ(clean_values(preset.effects, values), values) << effect_name(addition.type);

            // These turn the sound up, and that's too much for a few presets that already do the same.
            auto name      = effect_name(addition.type);
            bool is_louder = name == "Compressor" || name == "Dynamics";
            EXPECT_TRUE(is_louder || checker.check(*catalog, slot, values) == PresetCheck::Works) << name;

            // Every engine has a delay, and that's easy to tell apart.
            if (name == "Delay")
            {
                added = values;
            }
        }

        ASSERT_NE(added, preset.effects.values);

        // The delay runs first where that's possible.
        if (preset.effects.can_reorder)
        {
            auto last = std::ranges::find_if(added.order, [&](auto &&place) { return added.added[place] != ProcessorType::None; });
            std::rotate(added.order.begin(), last, last + 1);
            EXPECT_EQ(clean_values(preset.effects, added), added);
            EXPECT_EQ(checker.check(*catalog, slot, added), PresetCheck::Works);
        }

        auto values                    = default_values();
        values[Parameter::PresetIndex] = to_normalized(Parameter::PresetIndex, (double)slot);
        PluginState project{.values = values, .preset = preset.identity};
        auto [own_audio, own_saved] = play_offline(project);

        project.edits                   = {{.game = preset.identity.game, .fingerprint = preset.identity.fingerprint, .values = added}};
        auto [added_audio, added_saved] = play_offline(project);
        ASSERT_TRUE(added_saved);
        EXPECT_NE(added_audio, own_audio);
        EXPECT_EQ(added_saved->edits, project.edits);

        auto [reopened_audio, reopened_saved] = play_offline(added_saved.value());
        EXPECT_EQ(reopened_audio, added_audio);

        // Only the added one is left.
        for (std::size_t i{}; i < added.is_off.size(); ++i)
        {
            added.is_off[i] = preset.effects.types[i] != ProcessorType::None;
        }

        project.edits[0].values         = added;
        auto [alone_audio, alone_saved] = play_offline(project);
        EXPECT_NE(alone_audio, own_audio);
        EXPECT_NE(alone_audio, added_audio);
    }

    EXPECT_FALSE(engines.empty());
}

namespace
{

// Stands in for the editor, and keeps the changes that the processor sends back.
class Editor final : public U::ImplementsNonDestroyable<U::Directly<Vst::IConnectionPoint>>
{
public:
    tresult PLUGIN_API connect(Vst::IConnectionPoint *) override { return kResultOk; }
    tresult PLUGIN_API disconnect(Vst::IConnectionPoint *) override { return kResultOk; }
    tresult PLUGIN_API notify(Vst::IMessage *message) override
    {
        auto change = read_preset_message(message);
        if (change)
        {
            m_changes.emplace_back(change.value());
            m_thread = std::this_thread::get_id();
        }

        return kResultOk;
    }

    auto &changes() const noexcept { return m_changes; }
    auto  thread() const noexcept { return m_thread; }

private:
    std::vector<PresetChange> m_changes{};
    std::thread::id           m_thread{};
};

} // namespace

// The checker copies the engine to a folder in the temporary one first, so it can't start if there's a file in the way. Nobody knows if the values
// are safe then.
TEST_F(ProcessorTest, KeepsValuesThatCouldNotBeChecked)
{
    auto catalog = Catalog::shared();
    auto slot    = find_slot(
        *catalog,
        [](auto &&preset)
        { return preset.is_available && !preset.is_room && preset.mix == nullptr && preset.effects.types[0] == ProcessorType::Delay; }
    );
    ASSERT_LT(slot, PRESET_SLOT_COUNT);

    auto &preset  = (*catalog)[slot];
    auto  changed = preset.effects.values;
    for (auto &&knob : find_knobs(ProcessorType::Delay, changed.processors[0]))
    {
        if (knob.unit == "ms")
        {
            changed.processors[0][knob.value] = std::lerp(knob.minimum, knob.maximum, 0.3f);
        }
    }

    changed = clean_values(preset.effects, changed);
    ASSERT_NE(changed, preset.effects.values);

    auto values                    = default_values();
    values[Parameter::PresetIndex] = to_normalized(Parameter::PresetIndex, (double)slot);
    PluginState project{.values = values, .preset = preset.identity};
    auto        own_audio = play_offline(project).first;

    project.edits      = {{.game = preset.identity.game, .fingerprint = preset.identity.fingerprint, .values = changed}};
    auto changed_audio = play_offline(project).first;
    ASSERT_NE(changed_audio, own_audio);

    Editor editor{};
    auto   host = owned(new Vst::HostApplication{});
    Player player{default_values(), 48000.0, Vst::kOffline, host};
    ASSERT_EQ(player.processor().connect(&editor), kResultOk);

    std::array<wchar_t, 32768> old_folder{};
    ASSERT_NE(GetEnvironmentVariable(L"TMP", old_folder.data(), old_folder.size()), 0u);

    auto folder = std::filesystem::temp_directory_path() / "source-dsp-tests" / std::to_string(GetCurrentProcessId());
    std::filesystem::create_directories(folder);
    ASSERT_TRUE(write_file(folder / "source-dsp", ""));
    SetEnvironmentVariable(L"TMP", folder.c_str());
    load(player.processor(), project);

    // This one can't be checked either, so it goes back to the project's.
    auto another           = owned(new Vst::HostMessage{});
    auto switched_off      = changed;
    switched_off.is_off[0] = true;
    write_preset_message(another, {.slot = slot, .values = switched_off});
    EXPECT_EQ(player.processor().notify(another), kResultOk);

    auto request = owned(new Vst::HostMessage{});
    request->setMessageID(PROJECT_MESSAGE);
    EXPECT_EQ(player.processor().notify(request), kResultOk);
    SetEnvironmentVariable(L"TMP", old_folder.data());
    std::filesystem::remove_all(folder);

    ASSERT_EQ(editor.changes().size(), 2);
    for (auto &&change : editor.changes())
    {
        EXPECT_EQ(change.slot, slot);
        EXPECT_EQ(change.values, changed);
        EXPECT_EQ(change.result, PresetCheck::Unavailable);
    }

    EXPECT_EQ(player.play(make_sine()), own_audio);

    auto saved = save(player.processor());
    ASSERT_TRUE(saved);
    EXPECT_EQ(saved->edits, project.edits);

    // Changing it again checks it again.
    auto message = owned(new Vst::HostMessage{});
    write_preset_message(message, {.slot = slot, .values = changed});
    EXPECT_EQ(player.processor().notify(message), kResultOk);
    save(player.processor());

    auto restart_and_play = [](Player &restarted)
    {
        restarted.processor().setActive(false);
        restarted.processor().setActive(true);

        return restarted.play(make_sine());
    };
    Player checked{default_values(), 48000.0, Vst::kOffline};
    load(checked.processor(), project);
    EXPECT_EQ(restart_and_play(player), restart_and_play(checked));

    player.processor().disconnect(&editor);
}

// Nothing can play these, but the project still has them.
TEST_F(ProcessorTest, ResetsPresetsOfMissingGames)
{
    auto catalog = Catalog::shared();
    auto slot    = find_slot(*catalog, [](auto &&preset) { return !preset.is_available && preset.identity.fingerprint != 0; });
    if (slot == PRESET_SLOT_COUNT)
    {
        GTEST_SKIP() << "Every game is installed.";
    }

    auto       &preset = (*catalog)[slot];
    PluginState project{
        .values = default_values(),
        .edits  = {{.game = preset.identity.game, .fingerprint = preset.identity.fingerprint}},
    };
    project.edits[0].values.processors[0][0] = 0.5f;

    Player player{default_values()};
    load(player.processor(), project);
    auto change_to = [&](const PresetValues &values)
    {
        auto message = owned(new Vst::HostMessage{});
        write_preset_message(message, {.slot = slot, .values = values});
        EXPECT_EQ(player.processor().notify(message), kResultOk);

        return save(player.processor()).value().edits;
    };

    EXPECT_EQ(save(player.processor()).value().edits, project.edits);
    EXPECT_TRUE(change_to(preset.effects.values).empty());

    // Undo brings them back.
    EXPECT_EQ(change_to(project.edits[0].values), project.edits);
}

// The check runs on its own thread, but only the window's thread can tell the editor about it.
TEST_F(ProcessorTest, ChangesRefusedValuesBack)
{
    auto catalog = Catalog::shared();
    auto slot    = find_slot(*catalog, [](auto &&preset) { return preset.is_available && preset.identity.name == "Voice Chat"; });
    if (slot == PRESET_SLOT_COUNT && is_missing(COUNTER_STRIKE_2_APP_ID))
    {
        GTEST_SKIP() << "Neither Counter-Strike 2 nor Deadlock is installed.";
    }

    ASSERT_LT(slot, PRESET_SLOT_COUNT) << catalog->game_message();

    auto &effects  = (*catalog)[slot].effects;
    auto  accepted = effects.values;
    auto  refused  = effects.values;
    for (std::size_t i{}; i < effects.types.size(); ++i)
    {
        for (auto &&knob : find_knobs(effects.types[i], effects.values.processors[i]))
        {
            refused.processors[i][knob.value] = knob.maximum;
            if (accepted == effects.values && knob.choices.empty())
            {
                accepted.processors[i][knob.value] = std::lerp(accepted.processors[i][knob.value], knob.maximum, 0.01f);
            }
        }
    }

    // The processor rounds them like this too.
    accepted = clean_values(effects, accepted);
    refused  = clean_values(effects, refused);
    ASSERT_NE(accepted, effects.values);

    PresetChecker checker{};
    ASSERT_EQ(checker.check(*catalog, slot, accepted), PresetCheck::Works);
    ASSERT_EQ(checker.check(*catalog, slot, refused), PresetCheck::Refused);

    Editor editor{};
    auto   host      = owned(new Vst::HostApplication{});
    auto   processor = owned(new Processor{});
    ASSERT_EQ(processor->initialize(host), kResultOk);
    ASSERT_EQ(processor->connect(&editor), kResultOk);

    auto change_to = [&](const PresetValues &values)
    {
        auto message = owned(new Vst::HostMessage{});
        write_preset_message(message, {.slot = slot, .values = values});
        EXPECT_EQ(processor->notify(message), kResultOk);
    };
    auto run_messages = [&](std::size_t change_count, std::chrono::milliseconds duration)
    {
        auto end = std::chrono::steady_clock::now() + duration;
        while (std::chrono::steady_clock::now() < end && editor.changes().size() < change_count)
        {
            MSG message{};
            while (PeekMessage(&message, nullptr, 0, 0, PM_REMOVE) != FALSE)
            {
                DispatchMessage(&message);
            }

            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
    };

    change_to(accepted);
    run_messages(1, std::chrono::milliseconds{300});
    EXPECT_TRUE(editor.changes().empty());

    change_to(refused);
    run_messages(1, std::chrono::seconds{10});
    ASSERT_EQ(editor.changes().size(), 1);
    EXPECT_EQ(editor.changes()[0].slot, slot);
    EXPECT_EQ(editor.changes()[0].values, accepted);
    EXPECT_EQ(editor.changes()[0].result, PresetCheck::Refused);
    EXPECT_EQ(editor.thread(), std::this_thread::get_id());

    auto saved = save(*processor);
    ASSERT_TRUE(saved);
    ASSERT_EQ(saved->edits.size(), 1);
    EXPECT_EQ(saved->edits[0].values, accepted);

    // A project's values go back too, and the editor asks for them. It would show the project's otherwise, and the next save would lose them.
    auto &identity = (*catalog)[slot].identity;
    load(*processor, {.values = default_values(), .edits = {{.game = identity.game, .fingerprint = identity.fingerprint, .values = refused}}});
    auto request = owned(new Vst::HostMessage{});
    request->setMessageID(PROJECT_MESSAGE);
    EXPECT_EQ(processor->notify(request), kResultOk);
    ASSERT_EQ(editor.changes().size(), 2);
    EXPECT_EQ(editor.changes()[1].slot, slot);
    EXPECT_EQ(editor.changes()[1].values, effects.values);

    saved = save(*processor);
    ASSERT_TRUE(saved);
    EXPECT_TRUE(saved->edits.empty());

    processor->disconnect(&editor);
    processor->terminate();
}

// A preset that can't be used here plays nothing, but saving the project again shouldn't lose it.
TEST_F(ProcessorTest, KeepsLostPresetUntilAnotherIsPicked)
{
    PresetIdentity lost{.game = PresetGame::TeamFortress2, .name = "Not A Preset", .fingerprint = 1};
    auto           values          = default_values();
    values[Parameter::PresetIndex] = to_normalized(Parameter::PresetIndex, 7.0);

    auto processor = owned(new Processor{});
    processor->initialize(nullptr);
    load(*processor, {.values = values, .preset = lost});

    auto state = save(*processor);
    ASSERT_TRUE(state);
    EXPECT_EQ(state->preset, lost);
    EXPECT_EQ(state->values[Parameter::PresetIndex], 0.0);

    // From a newer version that has one more game.
    lost.game = (PresetGame)PRESET_GAME_COUNT;
    load(*processor, {.values = values, .preset = lost});
    state = save(*processor);
    ASSERT_TRUE(state);
    EXPECT_EQ(state->preset, lost);

    // Hosts send empty blocks when they only have parameter changes.
    int32                 index{};
    Vst::ParameterChanges changes{};
    changes.addParameterData(Parameter::PresetIndex, index)->addPoint(0, values[Parameter::PresetIndex], index);
    Vst::ProcessData data{};
    data.inputParameterChanges = &changes;
    processor->process(data);

    state = save(*processor);
    ASSERT_TRUE(state);
    EXPECT_EQ(state->preset, (*Catalog::shared())[7].identity);
    processor->terminate();
}
