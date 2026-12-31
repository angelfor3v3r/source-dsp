#pragma once

#include "effect/catalog.hpp"
#include "effect/effect_order.hpp"
#include "effect/preset_values.hpp"
#include "engine/engine.hpp"
#include "utility.hpp"

#include <pluginterfaces/base/funknown.h>
#include <pluginterfaces/base/ibstream.h>
#include <pluginterfaces/vst/ivstmessage.h>
#include <pluginterfaces/vst/vsttypes.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace source_dsp
{

// Saved projects refer to these. Never change them.
inline const Steinberg::FUID PROCESSOR_UID{0x6B1E5A0C, 0x3F7D4C52, 0x9A84D1E7, 0x20C6B93F};
inline const Steinberg::FUID CONTROLLER_UID{0xD4920F7B, 0x81CE4A36, 0xB5F0673A, 0x1E8D5C42};

// Saved projects refer to these too, so only add to the end.
enum Parameter : Steinberg::Vst::ParamID
{
    OutputGain = 0,
    PresetIndex,
    Mix,
    InputGain,
    DelayType,
    DelayTime,
    DelayFeedback,
    DelayTone,
    Bypass,
    DelayFilterType,
    DelaySync,
    DelaySteps,
    DelayPingPongPan,
    DelaySampleRate,
    DelayBits,
    DistortionOn,
    DistortionDrive,
    DistortionMix,
    PitchOn,
    PitchShift,
    PitchSlice,
    ChorusOn,
    ChorusRate,
    ChorusMix,
    ReverbOn,
    ReverbSize,
    ReverbDecay,
    ReverbTone,
    ReverbMix,
    DelayDiffusion,
    DelayChorus,
    DelayDrive,
    PositionMode,
    PositionAngle,
    PositionDistance,
    PositionLoudness,
    DelayMix,
    DelayPan,
    QualityOn,
    QualityRate,
    QualityBits,
    GateOn,
    GateThreshold,
    GateAttack,
    GateRelease,
    FilterOn,
    FilterType,
    FilterCutoff,
    FilterSlope,
    TremoloOn,
    TremoloWave,
    TremoloRate,
    TremoloDepth,
    PositionRoom,
    DiffuseOn,
    DiffuseSize,
    DiffuseMix,
    VoiceOn,
    VoiceCodecType,
    VoiceBitrate,
    VoiceRate,
    VoiceSpeexBitrate,
    VoicePacketLoss,

    // Where each effect is in the list, in the order of `EffectStep`.
    QualityPlace,
    VoicePlace,
    GatePlace,
    DistortionPlace,
    PitchPlace,
    FilterPlace,
    ChorusPlace,
    TremoloPlace,
    DiffusePlace,
    ReverbPlace,
    PresetPlace,
    DelayPlace,

    Seed,
    QualityMono,
};

constexpr std::size_t PARAMETER_COUNT = 77;

// `DelaySteps` counts these. A step is a 16th note, split like in FL Studio.
constexpr std::int32_t TICKS_PER_STEP = 48;

// Only shows messages in the editor.
constexpr Steinberg::Vst::ParamID STATUS_PARAMETER = 1000;

// The controller tells the processor about a voice change before it asks the host to read the latency again.
constexpr auto VOICE_MESSAGE         = "Voice";
constexpr auto VOICE_ON_ATTRIBUTE    = "On";
constexpr auto VOICE_CODEC_ATTRIBUTE = "Codec";

// The controller sends a preset's changed values with this. If they'd crash the engine, the processor sends back the ones it kept.
constexpr auto PRESET_MESSAGE          = "Preset";
constexpr auto PRESET_SLOT_ATTRIBUTE   = "Slot";
constexpr auto PRESET_VALUES_ATTRIBUTE = "Values";
constexpr auto PRESET_RESULT_ATTRIBUTE = "Result";

// The controller sends this once it has loaded a project. The processor answers with the values it kept, for each changed preset that doesn't play.
constexpr auto PROJECT_MESSAGE = "Project";

// The controller sends this when the editor opens or closes, so the processor only sends its sound while something shows it.
constexpr auto DISPLAY_MESSAGE = "Display";

// Plays the chosen preset with its own values, and keeps the changed ones.
constexpr auto COMPARE_MESSAGE = "Compare";

// Whether `DISPLAY_MESSAGE` or `COMPARE_MESSAGE` turns something on or off.
constexpr auto ON_ATTRIBUTE = "On";

// Tells the controller how long the plugin took to load.
constexpr auto LOADED_MESSAGE         = "Loaded";
constexpr auto MILLISECONDS_ATTRIBUTE = "Milliseconds";

struct ParameterRange
{
    double minimum{};
    double maximum{};
    double initial{};
    bool   is_logarithmic{};
};

constexpr std::array<ParameterRange, PARAMETER_COUNT> PARAMETER_RANGES{{
    {.minimum = -60.0, .maximum = 12.0, .initial = 0.0},
    {.minimum = 0.0, .maximum = PRESET_SLOT_COUNT - 1, .initial = 0.0},
    {.minimum = 0.0, .maximum = 100.0, .initial = 100.0},
    {.minimum = -24.0, .maximum = 24.0, .initial = 0.0},
    {.minimum = 0.0, .maximum = 2.0, .initial = 0.0},
    {.minimum = 10.0, .maximum = 2000.0, .initial = 250.0},
    {.minimum = 0.0, .maximum = 95.0, .initial = 50.0},
    {.minimum = 200.0, .maximum = 16000.0, .initial = 8000.0, .is_logarithmic = true},
    {.minimum = 0.0, .maximum = 1.0, .initial = 0.0},
    {.minimum = 0.0, .maximum = 3.0, .initial = 1.0},
    {.minimum = 0.0, .maximum = 1.0, .initial = 0.0},
    {.minimum = 1.0, .maximum = 16.0 * TICKS_PER_STEP, .initial = 4.0 * TICKS_PER_STEP},
    {.minimum = -100.0, .maximum = 100.0, .initial = -100.0},
    {.minimum = 1000.0, .maximum = 44100.0, .initial = 44100.0, .is_logarithmic = true},
    {.minimum = 2.0, .maximum = 16.0, .initial = 16.0},
    {.minimum = 0.0, .maximum = 1.0, .initial = 0.0},
    {.minimum = 0.0, .maximum = 48.0, .initial = 12.0},
    {.minimum = 0.0, .maximum = 100.0, .initial = 100.0},
    {.minimum = 0.0, .maximum = 1.0, .initial = 0.0},
    {.minimum = -12.0, .maximum = 12.0, .initial = 0.0},
    {.minimum = 20.0, .maximum = 80.0, .initial = 80.0},
    {.minimum = 0.0, .maximum = 1.0, .initial = 0.0},
    {.minimum = 0.1, .maximum = 8.0, .initial = 1.0, .is_logarithmic = true},
    {.minimum = 0.0, .maximum = 100.0, .initial = 50.0},
    {.minimum = 0.0, .maximum = 1.0, .initial = 0.0},
    {.minimum = 20.0, .maximum = 300.0, .initial = 100.0},
    {.minimum = 0.0, .maximum = 97.0, .initial = 80.0},
    {.minimum = 1000.0, .maximum = 16000.0, .initial = 6000.0, .is_logarithmic = true},
    {.minimum = 0.0, .maximum = 100.0, .initial = 50.0},
    {.minimum = 0.0, .maximum = 100.0, .initial = 0.0},
    {.minimum = 0.0, .maximum = 100.0, .initial = 0.0},
    {.minimum = 0.0, .maximum = 36.0, .initial = 0.0},
    {.minimum = 0.0, .maximum = 2.0, .initial = 0.0},
    {.minimum = -180.0, .maximum = 180.0, .initial = 0.0},
    {.minimum = 12.0, .maximum = 3600.0, .initial = 120.0, .is_logarithmic = true},
    {.minimum = 60.0, .maximum = 140.0, .initial = 90.0},
    {.minimum = 0.0, .maximum = 100.0, .initial = 50.0},
    {.minimum = -100.0, .maximum = 100.0, .initial = 0.0},
    {.minimum = 0.0, .maximum = 1.0, .initial = 0.0},
    {.minimum = 0.0, .maximum = 2.0, .initial = 0.0},
    {.minimum = 2.0, .maximum = 16.0, .initial = 8.0},
    {.minimum = 0.0, .maximum = 1.0, .initial = 0.0},
    {.minimum = -50.0, .maximum = 0.0, .initial = -30.0},
    {.minimum = 1.0, .maximum = 200.0, .initial = 5.0, .is_logarithmic = true},
    {.minimum = 10.0, .maximum = 1000.0, .initial = 100.0, .is_logarithmic = true},
    {.minimum = 0.0, .maximum = 1.0, .initial = 0.0},
    {.minimum = 0.0, .maximum = 2.0, .initial = 0.0},
    {.minimum = 50.0, .maximum = 16000.0, .initial = 1000.0, .is_logarithmic = true},
    {.minimum = 0.0, .maximum = 3.0, .initial = 1.0},
    {.minimum = 0.0, .maximum = 1.0, .initial = 0.0},
    {.minimum = 0.0, .maximum = 3.0, .initial = 0.0},
    {.minimum = 0.1, .maximum = 20.0, .initial = 4.0, .is_logarithmic = true},
    {.minimum = 0.0, .maximum = 100.0, .initial = 50.0},
    {.minimum = 0.0, .maximum = 1.0, .initial = 1.0},
    {.minimum = 0.0, .maximum = 1.0, .initial = 0.0},
    {.minimum = 5.0, .maximum = 100.0, .initial = 50.0},
    {.minimum = 0.0, .maximum = 100.0, .initial = 100.0},
    {.minimum = 0.0, .maximum = 1.0, .initial = 0.0},
    {.minimum = 0.0, .maximum = 1.0, .initial = 0.0},
    {.minimum = 1.4, .maximum = 22.0, .initial = 22.0, .is_logarithmic = true},
    {.minimum = 0.0, .maximum = 1.0, .initial = 1.0},
    {.minimum = 0.0, .maximum = 4.0, .initial = 3.0},
    {.minimum = 0.0, .maximum = 100.0, .initial = 0.0},
    {.minimum = 1.0, .maximum = 12.0, .initial = 1.0},
    {.minimum = 1.0, .maximum = 12.0, .initial = 2.0},
    {.minimum = 1.0, .maximum = 12.0, .initial = 3.0},
    {.minimum = 1.0, .maximum = 12.0, .initial = 4.0},
    {.minimum = 1.0, .maximum = 12.0, .initial = 5.0},
    {.minimum = 1.0, .maximum = 12.0, .initial = 6.0},
    {.minimum = 1.0, .maximum = 12.0, .initial = 7.0},
    {.minimum = 1.0, .maximum = 12.0, .initial = 8.0},
    {.minimum = 1.0, .maximum = 12.0, .initial = 9.0},
    {.minimum = 1.0, .maximum = 12.0, .initial = 10.0},
    {.minimum = 1.0, .maximum = 12.0, .initial = 11.0},
    {.minimum = 1.0, .maximum = 12.0, .initial = 12.0},
    {.minimum = 1.0, .maximum = 1000.0, .initial = DEFAULT_SEED},
    {.minimum = 0.0, .maximum = 1.0, .initial = 0.0},
}};

inline auto to_plain(std::size_t parameter, double normalized) noexcept
{
    auto &range = PARAMETER_RANGES[parameter];
    if (range.is_logarithmic)
    {
        return range.minimum * std::pow(range.maximum / range.minimum, normalized);
    }

    return range.minimum + normalized * (range.maximum - range.minimum);
}

inline auto to_normalized(std::size_t parameter, double plain) noexcept
{
    auto &range = PARAMETER_RANGES[parameter];
    if (range.is_logarithmic)
    {
        return std::log(plain / range.minimum) / std::log(range.maximum / range.minimum);
    }

    return (plain - range.minimum) / (range.maximum - range.minimum);
}

// Normalized values, in the order of `Parameter`.
using ParameterValues = std::array<double, PARAMETER_COUNT>;

ParameterValues default_values() noexcept;

// Takes the normalized value of each effect's place, in the order of `EffectStep`.
EffectOrder effect_order(std::span<const double, EFFECT_STEP_COUNT> places);

struct PluginState
{
    ParameterValues               values{};
    std::optional<PresetIdentity> preset{};
    std::vector<PresetEdit>       edits{};
};

// Values that older versions didn't save keep their defaults.
std::optional<PluginState> read_state(Steinberg::IBStream *stream);
bool                       write_state(Steinberg::IBStream *stream, const PluginState &state);

struct PresetChange
{
    std::size_t  slot{};
    PresetValues values{};

    // Only the processor's answers use this.
    PresetCheck result{};
};

// Returns nothing if the message is something else.
std::optional<PresetChange> read_preset_message(Steinberg::Vst::IMessage *message);
void                        write_preset_message(Steinberg::Vst::IMessage *message, const PresetChange &change);

// What a preset file holds, which is the game's preset that it's based on and the changed values.
struct SavedPreset
{
    PresetIdentity identity{};
    PresetValues   values{};

    bool operator== (const SavedPreset &) const = default;
};

// Returns nothing if the file is damaged, or from a version that this one doesn't know.
std::optional<SavedPreset> read_preset(Steinberg::IBStream *stream);
bool                       write_preset(Steinberg::IBStream *stream, const SavedPreset &preset);

// Selects the slot that the saved preset has now. Returns what to tell the user if it's not the same preset anymore.
std::string select_saved_preset(PluginState &state, const Catalog &catalog);

} // namespace source_dsp
