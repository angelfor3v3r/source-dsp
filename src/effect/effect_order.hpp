#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace source_dsp
{

// Everything that can trade places, in the order it runs by default. The parameters and the rows in the editor's list are in this order too.
enum class EffectStep : std::uint8_t
{
    Quality = 0,
    Voice,
    Gate,
    Distortion,
    Pitch,
    Filter,
    Chorus,
    Tremolo,
    Diffusor,
    Reverb,
    Preset,
    Delay,
};

constexpr std::size_t EFFECT_STEP_COUNT = 12;

static_assert(EFFECT_STEP_COUNT == (std::size_t)EffectStep::Delay + 1);

// From the first to the last.
using EffectOrder = std::array<EffectStep, EFFECT_STEP_COUNT>;

constexpr EffectOrder DEFAULT_EFFECT_ORDER{
    EffectStep::Quality,
    EffectStep::Voice,
    EffectStep::Gate,
    EffectStep::Distortion,
    EffectStep::Pitch,
    EffectStep::Filter,
    EffectStep::Chorus,
    EffectStep::Tremolo,
    EffectStep::Diffusor,
    EffectStep::Reverb,
    EffectStep::Preset,
    EffectStep::Delay,
};

} // namespace source_dsp
