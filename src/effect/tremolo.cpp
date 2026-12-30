#include "tremolo.hpp"

#include "block.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace source_dsp
{

namespace
{

constexpr std::int32_t LFO_WAVE = 0;
constexpr std::int32_t LFO_RATE = 1;

// The LFO goes from 0 to this at a gain of 1.
constexpr auto LFO_PEAK = 16383.0f;

// How much of the way to the wave the volume goes per sample. It takes about a millisecond, so the jumps in a square or a saw don't click.
constexpr auto VOLUME_STEP = 0.0225f;

} // namespace

void Tremolo::process(Block &block, Waveform waveform, float hertz, float depth)
{
    // The LFO ignores its input.
    Block wave{};
    m_oscillator.process(
        wave, {{{.parameter = LFO_WAVE, .value = (float)waveform}, {.parameter = LFO_RATE, .value = hertz}}}, depth > 0.0f ? 1.0f : 0.0f
    );
    if (m_is_at_start)
    {
        m_volume      = (float)wave[0].left / LFO_PEAK;
        m_depth       = depth;
        m_is_at_start = false;
    }

    if (depth == 0.0f && m_depth == 0.0f)
    {
        m_volume = 0.0f;

        return;
    }

    for (std::size_t i{}; i < BLOCK_FRAMES; ++i)
    {
        m_volume    += ((float)wave[i].left / LFO_PEAK - m_volume) * VOLUME_STEP;
        auto amount  = std::lerp(m_depth, depth, block_progress(i));
        block[i]     = amplify(block[i], std::lerp(1.0f, m_volume, amount));
    }

    m_depth = depth;
}

void Tremolo::clear()
{
    m_oscillator.clear();
    m_is_at_start = true;
}

} // namespace source_dsp
