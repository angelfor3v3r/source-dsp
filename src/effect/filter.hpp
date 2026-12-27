#pragma once

#include "block.hpp"
#include "effect_unit.hpp"
#include "fading_slot.hpp"

#include <cstdint>

namespace source_dsp
{

// In the order of the engine's own filter types.
enum class FilterKind : std::uint8_t
{
    Lowpass = 0,
    Highpass,
    Bandpass,
};

// How much a filter cuts per octave, in the order of the engine's own filter qualities. A bandpass splits it between its two sides.
enum class Slope : std::uint8_t
{
    Db6 = 0,
    Db12,
    Db18,
    Db24,
};

// Returns every parameter of the engine's filter.
EffectUnit::Values filter_values(FilterKind kind, Slope slope, float hertz) noexcept;

// Loud sounds overflow the engine's filter at low cutoffs, which leaves spikes in them. This makes them quiet enough for it. It also makes quiet
// sounds rough, so run the filter without this too and use `replace_overflows`.
SlotLevels filter_levels(FilterKind kind, float hertz);

// Takes the samples that overflowed in `block` from `safe`, which is the same sound filtered with `filter_levels`.
void replace_overflows(Block &block, const Block &safe, const SlotLevels &safe_levels) noexcept;

} // namespace source_dsp
