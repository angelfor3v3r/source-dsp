#include "filter.hpp"

#include "block.hpp"
#include "effect_unit.hpp"
#include "engine/engine.hpp"
#include "fading_slot.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace source_dsp
{

namespace
{

constexpr std::int32_t FILTER_TYPE    = 0;
constexpr std::int32_t FILTER_CUTOFF  = 1;
constexpr std::int32_t FILTER_WIDTH   = 2;
constexpr std::int32_t FILTER_QUALITY = 3;
constexpr std::int32_t FILTER_GAIN    = 4;

// The two sides of a bandpass overlap, so this makes up for what each slope takes away in the middle.
constexpr std::array BANDPASS_GAINS{1.25f, 1.25f, 1.4f, 1.57f};

// The engine's bandpass is a highpass at the cutoff and a lowpass above it. Center it on `hertz`, an octave to each side.
auto engine_cutoff(FilterKind kind, float hertz) noexcept
{
    return kind == FilterKind::Bandpass ? hertz / 2.0f : hertz;
}

} // namespace

EffectUnit::Values filter_values(FilterKind kind, Slope slope, float hertz) noexcept
{
    bool is_bandpass = kind == FilterKind::Bandpass;

    return {{
        {.parameter = FILTER_TYPE, .value = (float)kind},
        {.parameter = FILTER_CUTOFF, .value = engine_cutoff(kind, hertz)},
        {.parameter = FILTER_WIDTH, .value = is_bandpass ? hertz * 1.5f : 0.0f},
        {.parameter = FILTER_QUALITY, .value = (float)slope},
        {.parameter = FILTER_GAIN, .value = is_bandpass ? BANDPASS_GAINS[(std::size_t)slope] : 1.0f},
    }};
}

SlotLevels filter_levels(FilterKind kind, float hertz)
{
    // Measured with noise and square waves, which are the worst for it.
    auto loudest = std::clamp(engine_cutoff(kind, hertz) * 50.0f, 2000.0f, SAMPLE_SCALE * 4.0f);
    auto scale   = std::min(loudest / SAMPLE_SCALE, 1.0f);

    return {.scale = scale, .limit = loudest / scale};
}

void replace_overflows(Block &block, const Block &safe, const SlotLevels &safe_levels) noexcept
{
    // Rounding never puts the two more than 6 steps apart, and an overflow quickly goes far past that.
    constexpr auto LARGEST_GAP = 8.0f;

    auto largest_gap = (std::int32_t)(LARGEST_GAP / safe_levels.scale);
    auto pick        = [&](std::int32_t sample, std::int32_t safe_sample) noexcept
    { return std::abs((std::int64_t)sample - safe_sample) > largest_gap ? safe_sample : sample; };
    for (std::size_t i{}; i < BLOCK_FRAMES; ++i)
    {
        block[i] = {.left = pick(block[i].left, safe[i].left), .right = pick(block[i].right, safe[i].right)};
    }
}

} // namespace source_dsp
