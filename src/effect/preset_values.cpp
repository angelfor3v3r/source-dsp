#include "preset_values.hpp"

#include "block.hpp"
#include "catalog.hpp"
#include "engine/engine.hpp"
#include "engine/steam.hpp"
#include "room_chain.hpp"
#include "utility.hpp"

#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

using namespace std::string_view_literals;

namespace source_dsp
{

namespace
{

constexpr std::array FILTER_NAMES{"Lowpass"sv, "Highpass"sv};
constexpr std::array SWITCH_NAMES{"Off"sv, "On"sv};
constexpr std::array WAVE_NAMES{"Sine"sv, "Triangle"sv, "Square"sv, "Saw"sv, "Random"sv};

// The places of the values that decide what the others do.
constexpr std::size_t DELAY_KIND    = 0;
constexpr std::size_t DELAY_TIME    = 1;
constexpr std::size_t FILTER_WIDTH  = 2;
constexpr std::size_t REVERB_WIDTH  = 9;
constexpr std::size_t REVERB_HEIGHT = 11;
constexpr std::size_t WIDTH_DECAY   = 12;
constexpr std::size_t HEIGHT_DECAY  = 14;

constexpr std::size_t MIX_DELAY_HAS_FILTER = 6;
constexpr std::size_t MIX_FILTER_TYPE      = 3;
constexpr std::size_t MIX_BOX_WIDTH        = 6;
constexpr std::size_t MIX_BOX_HEIGHT       = 7;
constexpr std::size_t MIX_BOX_DEPTH        = 8;
constexpr std::size_t MIX_BAND_IS_ON       = 8;

constexpr std::size_t MIX_COMPRESSOR_THRESHOLD = 4;
constexpr std::size_t MIX_COMPRESSOR_RATIO     = 7;
constexpr std::size_t MIX_COMPRESSOR_VOLUME    = 10;
constexpr std::size_t MIX_COMPRESSOR_IS_ON     = 13;

// At 0, the engine uses a volume of its own for some effects, and a reverb's is 4. This is quiet enough to turn them off.
constexpr auto LOWEST_VOLUME = 0.01f;

// The engine's kinds of delay that have a filter.
constexpr std::int32_t DELAY_LOWPASS        = 2;
constexpr std::int32_t DELAY_FILTERED       = 4;
constexpr std::int32_t DELAY_LOWPASS_4_TAPS = 5;

bool has_any(const ProcessorValues &values, std::size_t first, std::size_t last)
{
    return std::any_of(values.begin() + (std::ptrdiff_t)first, values.begin() + (std::ptrdiff_t)last + 1, [](float value) { return value != 0.0f; });
}

auto find_delay_knobs(const ProcessorValues &values) noexcept
{
    std::vector<PresetKnob> knobs{};

    // Below 0, the engine works out the time from the size of the room instead.
    if (values[DELAY_TIME] >= 0.0f)
    {
        knobs.emplace_back("Time", "ms", DELAY_TIME, 1.0f, 1000.0f);
    }

    knobs.emplace_back("Feedback", "", 2, 0.0f, 0.95f, 2);
    knobs.emplace_back("Volume", "x", 3, LOWEST_VOLUME, 3.0f, 2);

    auto kind = (std::int32_t)values[DELAY_KIND];
    if (kind == DELAY_LOWPASS || kind == DELAY_FILTERED || kind == DELAY_LOWPASS_4_TAPS)
    {
        knobs.emplace_back("Tone", "Hz", 5, 200.0f, 10000.0f, 0, true);
    }

    return knobs;
}

auto find_reverb_knobs(const ProcessorValues &values)
{
    std::vector<PresetKnob> knobs{};

    // A reverb is either a range of delays, or one for each direction of the room.
    if (has_any(values, REVERB_WIDTH, REVERB_HEIGHT))
    {
        knobs.emplace_back("Width", "ms", 9, 0.0f, 500.0f);
        knobs.emplace_back("Depth", "ms", 10, 0.0f, 500.0f);
        knobs.emplace_back("Height", "ms", 11, 0.0f, 500.0f);
    }
    else
    {
        knobs.emplace_back("Longest delay", "ms", 0, 1.0f, 500.0f);
        knobs.emplace_back("Shortest delay", "ms", 1, 1.0f, 500.0f);
        knobs.emplace_back("Delays", "", 2, 1.0f, 12.0f);
    }

    if (has_any(values, REVERB_WIDTH, REVERB_HEIGHT) && has_any(values, WIDTH_DECAY, HEIGHT_DECAY))
    {
        knobs.emplace_back("Width decay", "", 12, -0.95f, 0.95f, 2);
        knobs.emplace_back("Depth decay", "", 13, -0.95f, 0.95f, 2);
        knobs.emplace_back("Height decay", "", 14, -0.95f, 0.95f, 2);
    }
    else
    {
        knobs.emplace_back("Decay", "", 3, 0.0f, 0.95f, 2);
    }

    knobs.emplace_back("Volume", "x", 4, LOWEST_VOLUME, 4.0f, 2);
    knobs.emplace_back("Tone", "Hz", 5, 200.0f, 10000.0f, 0, true);

    // The others have no speed for it, so it would do nothing.
    if (values[REVERB_WOBBLE] != 0.0f)
    {
        knobs.emplace_back("Wobble", "ms", REVERB_WOBBLE, 0.0f, 20.0f, 1);
    }

    return knobs;
}

auto find_filter_knobs(const ProcessorValues &values) noexcept
{
    std::vector<PresetKnob> knobs{};

    // With a width, the engine always uses a bandpass and ignores the type.
    bool is_bandpass = values[FILTER_WIDTH] != 0.0f;
    if (!is_bandpass)
    {
        knobs.emplace_back(PresetKnob{.name = "Type", .value = 0, .maximum = 1.0f, .choices = FILTER_NAMES});
    }

    knobs.emplace_back("Cutoff", "Hz", 1, 100.0f, 10000.0f, 0, true);

    if (is_bandpass)
    {
        knobs.emplace_back("Width", "Hz", FILTER_WIDTH, 100.0f, 10000.0f, 0, true);
    }

    knobs.emplace_back("Volume", "x", 4, 0.0f, 3.0f, 2);

    return knobs;
}

auto find_mix_delay_knobs(const ProcessorValues &values) noexcept
{
    std::vector<PresetKnob> knobs{
        {.name = "Time", .unit = "ms", .value = 0, .minimum = 1.0f, .maximum = 1000.0f},
        {.name = "Dry", .unit = "dB", .value = 1, .minimum = -60.0f, .maximum = 0.0f, .decimals = 1},
        {.name = "Volume", .unit = "dB", .value = 2, .minimum = -60.0f, .maximum = 6.0f, .decimals = 1},
        {.name = "Feedback", .unit = "dB", .value = 3, .minimum = -60.0f, .maximum = -1.0f, .decimals = 1},
        {.name = "Width", .value = 4, .minimum = -1.0f, .maximum = 1.0f, .decimals = 2},
    };
    if (values[MIX_DELAY_HAS_FILTER] != 0.0f)
    {
        knobs.emplace_back("Tone", "Hz", 5, 200.0f, 20000.0f, 0, true);
    }

    return knobs;
}

auto find_mix_box_knobs(const ProcessorValues &values) noexcept
{
    std::vector<PresetKnob> knobs{};

    // Its delays are one for each direction of the room. If any of those is 0, the game ignores all three and uses a range instead.
    bool is_range = values[MIX_BOX_WIDTH] == 0.0f || values[MIX_BOX_HEIGHT] == 0.0f || values[MIX_BOX_DEPTH] == 0.0f;
    if (is_range)
    {
        knobs.emplace_back("Longest delay", "ms", 0, 1.0f, 500.0f);
        knobs.emplace_back("Shortest delay", "ms", 1, 1.0f, 500.0f);
    }
    else
    {
        knobs.emplace_back("Width", "ms", MIX_BOX_WIDTH, 1.0f, 500.0f);
        knobs.emplace_back("Depth", "ms", MIX_BOX_DEPTH, 1.0f, 500.0f);
        knobs.emplace_back("Height", "ms", MIX_BOX_HEIGHT, 1.0f, 500.0f);
    }

    knobs.emplace_back("Delays", "", 2, 1.0f, 16.0f);
    knobs.emplace_back("Decay", "", 9, 0.0f, 0.95f, 2);

    if (!is_range)
    {
        knobs.emplace_back("Width decay", "", 10, -0.95f, 0.95f, 2);
        knobs.emplace_back("Depth decay", "", 12, -0.95f, 0.95f, 2);
        knobs.emplace_back("Height decay", "", 11, -0.95f, 0.95f, 2);
    }

    knobs.emplace_back("Volume", "dB", 13, -30.0f, 12.0f, 1);
    knobs.emplace_back("Taps", "", 14, 0.0f, 1.0f, 2);
    knobs.emplace_back("Tone", "Hz", 15, 200.0f, 20000.0f, 0, true);
    knobs.emplace_back("Wobble", "ms", 4, 0.0f, 20.0f, 1);

    // How long the delays keep a random length, as a multiple of their own. The game calls this a rate, but higher is slower.
    knobs.emplace_back("Wobble time", "x", 5, 0.0f, 10.0f, 2);

    return knobs;
}

auto find_mix_filter_knobs(const ProcessorValues &values) noexcept
{
    std::vector<PresetKnob> knobs{
        {.name = "Cutoff", .unit = "Hz", .value = 1, .minimum = 100.0f, .maximum = 20000.0f, .is_logarithmic = true},
        {.name = "Resonance", .value = 2, .minimum = 0.1f, .maximum = 2.0f, .decimals = 2, .is_logarithmic = true},
    };

    // The game's numbers for the filters that turn a part of the sound up or down. The others ignore the gain.
    constexpr auto PEAK       = 4.0f;
    constexpr auto HIGH_SHELF = 6.0f;
    if (values[MIX_FILTER_TYPE] >= PEAK && values[MIX_FILTER_TYPE] <= HIGH_SHELF)
    {
        knobs.emplace_back("Gain", "dB", 0, -30.0f, 12.0f, 1);
    }

    return knobs;
}

auto find_mix_equalizer_knobs(const ProcessorValues &values) noexcept
{
    constexpr std::array    NAMES{"Band 1"sv, "Band 2"sv, "Band 3"sv, "Band 4"sv, "Band 5"sv, "Band 6"sv, "Band 7"sv, "Band 8"sv};
    std::vector<PresetKnob> knobs{};
    for (std::size_t i{}; i < NAMES.size(); ++i)
    {
        if (values[MIX_BAND_IS_ON + i] != 0.0f)
        {
            knobs.emplace_back(NAMES[i], "dB", i, -30.0f, 12.0f, 1);
        }
    }

    return knobs;
}

auto find_mix_3_band_knobs(const ProcessorValues &values) noexcept
{
    constexpr std::array    THRESHOLDS{"Low threshold"sv, "Mid threshold"sv, "High threshold"sv};
    constexpr std::array    RATIOS{"Low ratio"sv, "Mid ratio"sv, "High ratio"sv};
    constexpr std::array    VOLUMES{"Low volume"sv, "Mid volume"sv, "High volume"sv};
    std::vector<PresetKnob> knobs{
        {.name = "Low split", .unit = "Hz", .value = 0, .minimum = 20.0f, .maximum = 5000.0f, .is_logarithmic = true},
        {.name = "High split", .unit = "Hz", .value = 1, .minimum = 200.0f, .maximum = 20000.0f, .is_logarithmic = true},
        {.name = "Depth", .value = 3, .maximum = 1.0f, .decimals = 2},
        {.name = "Volume", .unit = "dB", .value = 2, .minimum = -30.0f, .maximum = 12.0f, .decimals = 1},
    };
    for (std::size_t i{}; i < THRESHOLDS.size(); ++i)
    {
        if (values[MIX_COMPRESSOR_IS_ON + i] != 0.0f)
        {
            knobs.emplace_back(THRESHOLDS[i], "dB", MIX_COMPRESSOR_THRESHOLD + i, -60.0f, 0.0f, 1);
            knobs.emplace_back(RATIOS[i], "", MIX_COMPRESSOR_RATIO + i, 1.0f, 40.0f, 1, true);
            knobs.emplace_back(VOLUMES[i], "dB", MIX_COMPRESSOR_VOLUME + i, -30.0f, 12.0f, 1);
        }
    }

    return knobs;
}

// Loud noise finds more problems than silence.
auto make_noise(std::size_t frame_count)
{
    Random                    random{};
    std::vector<StereoSample> sound(frame_count);
    for (auto &&frame : sound)
    {
        constexpr std::int32_t LOUD = 29000;
        frame                       = make_noise_frame(random, LOUD);
    }

    return sound;
}

// Where each effect of a preset is after cleaning. Nothing if it was removed, or if there wasn't one.
using ProcessorPlaces = std::array<std::optional<std::size_t>, MAX_PROCESSOR_COUNT>;

// Returns the order that the effects have in `order`, with the places they have now. Places without an effect stay where they are, so this is the
// default order again if nothing moved.
auto clean_order(const EnginePreset &preset, const ProcessorPlaces &places, const ProcessorOrder &order)
{
    std::bitset<MAX_PROCESSOR_COUNT> is_left{};
    for (std::size_t i{}; i < preset.types.size(); ++i)
    {
        is_left[i] = preset.types[i] != ProcessorType::None;
    }

    auto        is_effect = is_left;
    auto        cleaned   = DEFAULT_PROCESSOR_ORDER;
    std::size_t next{};
    auto        append = [&](std::size_t place) noexcept
    {
        if (!is_left[place])
        {
            return;
        }

        while (!is_effect[next])
        {
            ++next;
        }

        is_left[place]  = false;
        cleaned[next++] = (std::uint8_t)place;
    };

    for (auto &&place : order)
    {
        if (place < places.size() && places[place])
        {
            append(places[place].value());
        }
    }

    // A damaged project could leave some out.
    for (std::size_t i{}; i < preset.types.size(); ++i)
    {
        append(i);
    }

    return cleaned;
}

} // namespace

std::string_view effect_name(ProcessorType type) noexcept
{
    switch (type)
    {
    case ProcessorType::Delay:
    case ProcessorType::MixDelay:
    case ProcessorType::RoomDelay: return "Delay";

    case ProcessorType::Reverb:
    case ProcessorType::RoomReverb: return "Reverb";

    case ProcessorType::Filter:
    case ProcessorType::MixFilter: return "Filter";

    case ProcessorType::Chorus:     return "Chorus";
    case ProcessorType::Pitch:      return "Pitch";
    case ProcessorType::Envelope:   return "Envelope";
    case ProcessorType::Oscillator: return "LFO";
    case ProcessorType::Gate:       return "Gate";

    case ProcessorType::ModulatedDelay:
    case ProcessorType::MixModulatedDelay: return "Moving delay";

    case ProcessorType::Diffusor:
    case ProcessorType::MixDiffusor: return "Diffusor";

    case ProcessorType::Distortion: return "Distortion";

    case ProcessorType::MixBoxverb:
    case ProcessorType::MixBoxverb2: return "Box reverb";

    case ProcessorType::MixFreeverb:      return "Freeverb";
    case ProcessorType::MixPlateReverb:   return "Plate reverb";
    case ProcessorType::MixShaper:        return "Shaper";
    case ProcessorType::MixCompressor:    return "Compressor";
    case ProcessorType::MixDynamics:      return "Dynamics";
    case ProcessorType::MixAutoFilter:    return "Moving filter";
    case ProcessorType::MixOscillator:    return "Noise";
    case ProcessorType::MixEqualizer:     return "Equalizer";
    case ProcessorType::MixConvolution:   return "Convolution";
    case ProcessorType::MixFlanger:       return "Flanger";
    case ProcessorType::MixDynamics3Band: return "3-band compressor";
    case ProcessorType::RoomLowpass:      return "Lowpass";
    case ProcessorType::RoomWobble:       return "Wobble";
    case ProcessorType::RoomStereo:       return "Left delay";
    case ProcessorType::None:             break;
    }

    return "";
}

std::vector<PresetKnob> find_knobs(ProcessorType type, const ProcessorValues &values)
{
    switch (type)
    {
    case ProcessorType::Delay:  return find_delay_knobs(values);
    case ProcessorType::Reverb: return find_reverb_knobs(values);
    case ProcessorType::Filter: return find_filter_knobs(values);

    case ProcessorType::Chorus:
    {
        return {
            {.name = "Wave", .value = 0, .maximum = 4.0f, .choices = WAVE_NAMES},
            {.name = "Rate", .unit = "Hz", .value = 1, .minimum = 0.1f, .maximum = 20.0f, .decimals = 1, .is_logarithmic = true},
            {.name = "Mix", .value = 3, .maximum = 1.0f, .decimals = 2},
        };
    }

    case ProcessorType::Pitch:
    {
        return {
            {.name = "Pitch", .unit = "x", .value = 0, .minimum = 0.5f, .maximum = 2.0f, .decimals = 2, .is_logarithmic = true},
            {.name = "Slice", .unit = "ms", .value = 1, .minimum = 20.0f, .maximum = 100.0f},
        };
    }

    case ProcessorType::Oscillator:
    {
        return {
            {.name = "Wave", .value = 0, .maximum = 4.0f, .choices = WAVE_NAMES},
            {.name = "Rate", .unit = "Hz", .value = 1, .minimum = 0.1f, .maximum = 5000.0f, .decimals = 1, .is_logarithmic = true},
            {.name = "Volume", .unit = "x", .value = 3, .maximum = 1.0f, .decimals = 2},
        };
    }

    case ProcessorType::Gate:
    {
        return {
            {.name = "Level", .unit = "dB", .value = 0, .minimum = -60.0f, .maximum = 0.0f},
            {.name = "Attack", .unit = "ms", .value = 1, .minimum = 1.0f, .maximum = 500.0f},
            {.name = "Release", .unit = "ms", .value = 2, .minimum = 1.0f, .maximum = 1000.0f},
        };
    }

    case ProcessorType::ModulatedDelay:
    {
        return {
            {.name = "Time", .unit = "ms", .value = 1, .minimum = 1.0f, .maximum = 500.0f},
            {.name = "Feedback", .value = 2, .maximum = 0.95f, .decimals = 2},
            {.name = "Volume", .unit = "x", .value = 3, .minimum = LOWEST_VOLUME, .maximum = 3.0f, .decimals = 2},
            {.name = "Rate", .unit = "Hz", .value = 8, .maximum = 10.0f, .decimals = 1},
            {.name = "Depth", .value = 9, .maximum = 1.0f, .decimals = 2},
            {.name = "Mix", .value = 11, .maximum = 1.0f, .decimals = 2},
        };
    }

    case ProcessorType::Diffusor:
    {
        return {
            {.name = "Size", .value = 0, .maximum = 1.0f, .decimals = 2},
            {.name = "Stages", .value = 1, .minimum = 1.0f, .maximum = 4.0f},
            {.name = "Feedback", .value = 2, .maximum = 0.9f, .decimals = 2},
            {.name = "Volume", .unit = "x", .value = 3, .minimum = 0.1f, .maximum = 1.5f, .decimals = 2, .is_zero_one = true},
        };
    }

    case ProcessorType::Distortion:
    {
        return {
            {.name = "Drive", .unit = "x", .value = 0, .minimum = 0.1f, .maximum = 10.0f, .decimals = 1, .is_logarithmic = true},
            {.name = "Threshold", .value = 1, .maximum = 1.0f, .decimals = 2},
            {.name = "Mix", .value = 2, .maximum = 1.0f, .decimals = 2},
        };
    }

    case ProcessorType::MixDelay: return find_mix_delay_knobs(values);

    case ProcessorType::MixDiffusor:
    {
        return {
            {.name = "Size", .value = 0, .maximum = 1.0f, .decimals = 2},
            {.name = "Stages", .value = 1, .minimum = 1.0f, .maximum = 4.0f},
            {.name = "Feedback", .unit = "dB", .value = 2, .minimum = -60.0f, .maximum = -1.0f, .decimals = 1},
            {.name = "Volume", .unit = "dB", .value = 3, .minimum = -30.0f, .maximum = 0.0f, .decimals = 1},
        };
    }

    case ProcessorType::MixBoxverb:
    case ProcessorType::MixBoxverb2: return find_mix_box_knobs(values);

    case ProcessorType::MixFreeverb:
    {
        return {
            {.name = "Room size", .value = 0, .maximum = 1.0f, .decimals = 2},
            {.name = "Damping", .value = 1, .maximum = 1.0f, .decimals = 2},
            {.name = "Width", .value = 2, .maximum = 1.0f, .decimals = 2},
            {.name = "Reflections", .value = 3, .maximum = 1.0f, .decimals = 2},
        };
    }

    case ProcessorType::MixPlateReverb:
    {
        return {
            {.name = "Prefilter", .value = 0, .maximum = 1.0f, .decimals = 2},
            {.name = "Diffusion 1", .value = 1, .maximum = 0.95f, .decimals = 2},
            {.name = "Diffusion 2", .value = 2, .maximum = 0.95f, .decimals = 2},
            {.name = "Decay", .value = 3, .maximum = 0.95f, .decimals = 2},
            {.name = "Damping", .value = 4, .maximum = 1.0f, .decimals = 2},
            {.name = "Diffusion 3", .value = 5, .maximum = 0.95f, .decimals = 2},
            {.name = "Diffusion 4", .value = 6, .maximum = 0.95f, .decimals = 2},
        };
    }

    case ProcessorType::MixFilter: return find_mix_filter_knobs(values);

    case ProcessorType::MixShaper:
    {
        return {
            {.name = "Drive", .unit = "dB", .value = 0, .maximum = 30.0f, .decimals = 1},
            {.name = "Volume", .unit = "dB", .value = 1, .minimum = -30.0f, .maximum = 12.0f, .decimals = 1},
            {.name = "Mix", .value = 2, .maximum = 1.0f, .decimals = 2},
        };
    }

    case ProcessorType::MixCompressor:
    {
        return {
            {.name = "Threshold", .unit = "dB", .value = 0, .minimum = -60.0f, .maximum = 0.0f, .decimals = 1},
            {.name = "Ratio", .value = 1, .minimum = 1.0f, .maximum = 40.0f, .decimals = 1, .is_logarithmic = true},
            {.name = "Attack", .unit = "ms", .value = 2, .maximum = 500.0f},
            {.name = "Release", .unit = "ms", .value = 3, .minimum = 1.0f, .maximum = 2000.0f, .is_logarithmic = true},
            {.name = "Knee", .unit = "dB", .value = 4, .maximum = 24.0f, .decimals = 1},
            {.name = "Volume", .unit = "dB", .value = 5, .minimum = -30.0f, .maximum = 24.0f, .decimals = 1},
            {.name = "Mix", .value = 6, .maximum = 1.0f, .decimals = 2},
        };
    }

    case ProcessorType::MixDynamics:
    {
        return {
            {.name = "Gate", .unit = "dB", .value = 0, .minimum = -90.0f, .maximum = 0.0f, .decimals = 1},
            {.name = "Threshold", .unit = "dB", .value = 1, .minimum = -60.0f, .maximum = 0.0f, .decimals = 1},
            {.name = "Ratio", .value = 2, .minimum = 1.0f, .maximum = 40.0f, .decimals = 1, .is_logarithmic = true},
            {.name = "Limit", .unit = "dB", .value = 3, .minimum = -60.0f, .maximum = 0.0f, .decimals = 1},
            {.name = "Limit ratio", .value = 8, .minimum = 1.0f, .maximum = 40.0f, .decimals = 1, .is_logarithmic = true},
            {.name = "Attack", .unit = "ms", .value = 4, .maximum = 500.0f},
            {.name = "Release", .unit = "ms", .value = 5, .minimum = 1.0f, .maximum = 2000.0f, .is_logarithmic = true},
            {.name = "Volume", .unit = "dB", .value = 6, .minimum = -30.0f, .maximum = 24.0f, .decimals = 1},
            {.name = "Mix", .value = 7, .maximum = 1.0f, .decimals = 2},
        };
    }

    case ProcessorType::MixAutoFilter:
    {
        return {
            {.name = "Cutoff", .unit = "Hz", .value = 0, .minimum = 100.0f, .maximum = 20000.0f, .is_logarithmic = true},
            {.name = "Resonance", .value = 1, .minimum = 0.1f, .maximum = 2.0f, .decimals = 2, .is_logarithmic = true},
            {.name = "Wobble", .value = 2, .maximum = 48.0f, .decimals = 1},
            {.name = "Wobble rate", .unit = "Hz", .value = 3, .maximum = 10.0f, .decimals = 2},
            {.name = "Follow", .value = 4, .minimum = -48.0f, .maximum = 48.0f, .decimals = 1},
        };
    }

    case ProcessorType::MixModulatedDelay:
    {
        return {
            {.name = "Time", .unit = "ms", .value = 0, .minimum = 1.0f, .maximum = 1000.0f},
            {.name = "Feedback", .unit = "dB", .value = 1, .minimum = -60.0f, .maximum = -1.0f, .decimals = 1},
            {.name = "Volume", .unit = "dB", .value = 2, .minimum = -60.0f, .maximum = 6.0f, .decimals = 1},
            {.name = "Wobble", .value = 4, .maximum = 1.0f, .decimals = 2},
            {.name = "Wobble rate", .unit = "Hz", .value = 3, .maximum = 10.0f, .decimals = 2},
            {.name = "Tone", .unit = "Hz", .value = 5, .minimum = 200.0f, .maximum = 20000.0f, .is_logarithmic = true},
            {.name = "Resonance", .value = 6, .minimum = 0.1f, .maximum = 10.0f, .decimals = 2, .is_logarithmic = true},
        };
    }

    case ProcessorType::MixEqualizer: return find_mix_equalizer_knobs(values);

    case ProcessorType::MixConvolution:
    {
        return {
            {.name = "Volume", .unit = "dB", .value = 0, .minimum = -60.0f, .maximum = 6.0f, .decimals = 1},
            {.name = "Pre-delay", .unit = "ms", .value = 1, .maximum = 200.0f},
            {.name = "Mix", .value = 2, .maximum = 1.0f, .decimals = 2},
            {.name = "Low", .unit = "dB", .value = 3, .minimum = -30.0f, .maximum = 12.0f, .decimals = 1},
            {.name = "Mid", .unit = "dB", .value = 4, .minimum = -30.0f, .maximum = 12.0f, .decimals = 1},
            {.name = "High", .unit = "dB", .value = 5, .minimum = -30.0f, .maximum = 12.0f, .decimals = 1},
            {.name = "Low split", .unit = "Hz", .value = 6, .minimum = 20.0f, .maximum = 5000.0f, .is_logarithmic = true},
            {.name = "High split", .unit = "Hz", .value = 7, .minimum = 200.0f, .maximum = 20000.0f, .is_logarithmic = true},
        };
    }

    case ProcessorType::MixFlanger:
    {
        return {
            {.name = "Time", .unit = "ms", .value = 0, .minimum = 0.1f, .maximum = 20.0f, .decimals = 1},
            {.name = "Rate", .unit = "Hz", .value = 1, .maximum = 10.0f, .decimals = 2},
            {.name = "Depth", .value = 2, .maximum = 1.0f, .decimals = 2},
            {.name = "Feedback", .unit = "dB", .value = 3, .minimum = -60.0f, .maximum = -1.0f, .decimals = 1},
            {.name = "Dry", .value = 4, .maximum = 1.0f, .decimals = 2},
            {.name = "Volume", .unit = "dB", .value = 5, .minimum = -30.0f, .maximum = 12.0f, .decimals = 1},
            {.name = "Invert", .value = 6, .maximum = 1.0f, .choices = SWITCH_NAMES},
        };
    }

    case ProcessorType::MixDynamics3Band: return find_mix_3_band_knobs(values);

    // These limits are the game's own, and it cuts off higher values.
    case ProcessorType::RoomReverb:
    {
        return {
            {.name = "Size", .unit = "s", .value = 0, .minimum = 0.001f, .maximum = 0.1f, .decimals = 3},
            {.name = "Decay", .value = 1, .maximum = 1.0f, .decimals = 3},
            {.name = "Damping", .value = 2, .maximum = 1.0f, .choices = SWITCH_NAMES},
        };
    }

    case ProcessorType::RoomDelay:
    {
        return {
            {.name = "Time", .unit = "s", .value = 0, .minimum = 0.001f, .maximum = 0.4f, .decimals = 3},
            {.name = "Feedback", .value = 1, .maximum = 1.0f, .decimals = 3},
            {.name = "Damping", .value = 2, .maximum = 1.0f, .choices = SWITCH_NAMES},
        };
    }

    case ProcessorType::RoomStereo:
    {
        return {
            {.name = "Time", .unit = "s", .value = 0, .minimum = 0.001f, .maximum = 0.1f, .decimals = 3},
        };
    }

    // The game can only turn these on or off.
    case ProcessorType::RoomLowpass:
    case ProcessorType::RoomWobble:
    // The only one makes plain noise, so its speed does nothing.
    case ProcessorType::MixOscillator:
    case ProcessorType::None:
    case ProcessorType::Envelope:      break;
    }

    return {};
}

PresetValues clean_values(const EnginePreset &preset, const PresetValues &values)
{
    auto            placed   = values;
    auto            original = preset;
    ProcessorPlaces places{};
    for (std::size_t i{}; i < values.added.size(); ++i)
    {
        if (preset.types[i] != ProcessorType::None)
        {
            places[i] = i;
        }

        // Source carries echoes over by place, so the others have to stay where they are when one gets removed.
        auto place = original.add(values.added[i], preset.can_reorder ? i : 0);
        if (!place)
        {
            continue;
        }

        places[i]                        = place;
        placed.processors[place.value()] = values.processors[i];
        placed.is_off[place.value()]     = values.is_off[i];
    }

    auto cleaned  = original.values;
    cleaned.order = preset.can_reorder ? clean_order(original, places, values.order) : DEFAULT_PROCESSOR_ORDER;
    for (std::size_t i{}; i < original.types.size(); ++i)
    {
        cleaned.is_off[i] = placed.is_off[i] && original.types[i] != ProcessorType::None;

        for (auto &&knob : find_knobs(original.types[i], original.values.processors[i]))
        {
            auto value   = placed.processors[i][knob.value];
            auto own     = original.values.processors[i][knob.value];
            bool is_same = value == own || (knob.is_zero_one && own == 0.0f && value == 1.0f);

            // Some presets go past these limits themselves, so their own value is always fine.
            if (std::isfinite(value) && !is_same)
            {
                auto clamped                      = std::clamp(value, knob.minimum, knob.maximum);
                cleaned.processors[i][knob.value] = knob.decimals == 0 ? std::round(clamped) : clamped;
            }
        }
    }

    return cleaned;
}

const PresetValues *find_edit(std::span<const PresetEdit> edits, const CatalogPreset &preset) noexcept
{
    for (auto &&edit : edits)
    {
        if (edit.game == preset.identity.game && edit.fingerprint == preset.identity.fingerprint)
        {
            return &edit.values;
        }
    }

    return nullptr;
}

void store_edit(std::vector<PresetEdit> &edits, const CatalogPreset &preset, const PresetValues &values)
{
    auto &identity = preset.identity;
    std::erase_if(edits, [&](auto &&edit) { return edit.game == identity.game && edit.fingerprint == identity.fingerprint; });
    if (values != preset.effects.values)
    {
        edits.emplace_back(PresetEdit{.game = identity.game, .fingerprint = identity.fingerprint, .values = values});
    }
}

std::vector<PresetEdit> clean_edits(const Catalog &catalog, std::vector<PresetEdit> edits)
{
    // `Catalog::find` picks the same preset, so its changes have to go along.
    for (auto &&edit : edits)
    {
        auto slot = catalog.find_same(edit.game, edit.fingerprint);
        if (slot && find_edit(edits, catalog[slot.value()]) == nullptr)
        {
            edit.game = catalog[slot.value()].identity.game;
        }
    }

    for (std::size_t slot = 1; slot < PRESET_SLOT_COUNT && !edits.empty(); ++slot)
    {
        auto &preset = catalog[slot];
        auto *values = preset.is_available ? find_edit(edits, preset) : nullptr;
        if (values != nullptr)
        {
            store_edit(edits, preset, clean_values(preset.effects, *values));
        }
    }

    return edits;
}

PresetCheck PresetChecker::check(const Catalog &catalog, std::size_t slot, const PresetValues &values)
{
    auto effects = catalog[slot].effects.with(values);
    if (effects.is_empty())
    {
        return PresetCheck::Works;
    }

    auto to_check = [](bool works) noexcept { return works ? PresetCheck::Works : PresetCheck::Refused; };
    if (catalog[slot].mix != nullptr)
    {
        // Feedback that keeps getting louder takes a moment to show.
        constexpr std::size_t GRAPH_FRAMES = BLOCK_FRAMES * 172;

        auto sound = make_noise(GRAPH_FRAMES);

        return to_check(catalog[slot].mix->try_graph(catalog[slot].graph, values, sound));
    }

    if (catalog[slot].is_room)
    {
        if (m_room_process == nullptr || m_room_process->is_broken())
        {
            m_room_process = catalog.rooms()->start().value_or(nullptr);
        }

        if (m_room_process == nullptr)
        {
            return PresetCheck::Unavailable;
        }

        auto sound = make_noise(BLOCK_FRAMES * 20);

        return to_check(try_room(*m_room_process, to_room_values(effects), sound));
    }

    if (m_engine == nullptr)
    {
        auto directory = find_engine_directory();
        if (!directory)
        {
            return PresetCheck::Unavailable;
        }

        auto engine = Engine::load(directory.value(), {catalog.preset_text()});
        if (!engine)
        {
            return PresetCheck::Unavailable;
        }

        m_engine = std::move(engine.value());
    }

    auto preset = catalog[slot].engine_preset;
    m_engine->write_preset(preset, effects);

    auto sound = make_noise(BLOCK_FRAMES * 4);
    if (m_engine->try_preset(preset, sound))
    {
        return PresetCheck::Works;
    }

    m_engine = nullptr;

    return PresetCheck::Refused;
}

} // namespace source_dsp
