#include "quality.hpp"

#include "block.hpp"
#include "engine/engine.hpp"
#include "low_rates.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <span>

namespace source_dsp
{

namespace
{

auto make_gains(const QualitySettings &settings) noexcept
{
    std::array<float, 3> gains{};
    gains[(std::size_t)(settings.is_on ? settings.rate : SoundRate::Khz44)] = 1.0f;

    return gains;
}

auto mono_amount(const QualitySettings &settings) noexcept
{
    return settings.is_on && settings.is_mono ? 1.0f : 0.0f;
}

// Fades from one amount to the other.
void mix_to_mono(Block &block, float from, float to) noexcept
{
    for (std::size_t i{}; i < BLOCK_FRAMES; ++i)
    {
        auto middle = std::midpoint(block[i].left, block[i].right);
        block[i]    = blend(block[i], {.left = middle, .right = middle}, std::lerp(from, to, block_progress(i)));
    }
}

void reduce_bits(std::span<StereoSample> frames, std::int32_t bits) noexcept
{
    if (bits >= 16)
    {
        return;
    }

    for (auto &&frame : frames)
    {
        frame = round_to_bits(frame, bits);
    }
}

} // namespace

Quality::Quality(Engine &engine, const QualitySettings &settings) noexcept :
    m_engine{engine}, m_gains{make_gains(settings)}, m_mono{mono_amount(settings)}
{
    m_state.is_filled = true;
}

void Quality::process(Block &block, const QualitySettings &settings)
{
    auto mono = mono_amount(settings);
    if (m_mono != 0.0f || mono != 0.0f)
    {
        mix_to_mono(block, m_mono, mono);
    }

    m_mono = mono;

    auto         targets = make_gains(settings);
    std::int32_t bits    = settings.is_on ? settings.bits : 16;
    if (m_gains == targets && targets[(std::size_t)SoundRate::Khz44] == 1.0f)
    {
        m_state = {};
        reduce_bits(block, bits);

        return;
    }

    // The filters start out empty, so let them fill up for a block before fading to them. Otherwise, it clicks.
    if (!m_state.is_filled)
    {
        targets           = m_gains;
        m_state.is_filled = true;
    }

    Block     khz11{};
    std::span khz11_frames = std::span{khz11}.first<LowRates::KHZ11_FRAMES>();
    Block     khz22{};
    std::span khz22_frames = std::span{khz22}.first<LowRates::KHZ22_FRAMES>();
    m_state.rates.lower(block, khz11_frames, khz22_frames);

    // Sound files are rounded before the game plays them, so its smoothing comes after.
    reduce_bits(block, bits);
    reduce_bits(khz22_frames, bits);
    reduce_bits(khz11_frames, bits);
    m_state.rates.raise(m_engine, khz11, SoundRate::Khz11);
    m_state.rates.raise(m_engine, khz22, SoundRate::Khz22);

    std::array sounds{&khz11, &khz22, &block};
    for (std::size_t i{}; i < BLOCK_FRAMES; ++i)
    {
        auto  progress = block_progress(i);
        float left{};
        float right{};
        for (std::size_t j{}; j < sounds.size(); ++j)
        {
            auto gain  = std::lerp(m_gains[j], targets[j], progress);
            left      += (float)(*sounds[j])[i].left * gain;
            right     += (float)(*sounds[j])[i].right * gain;
        }

        block[i] = {.left = (std::int32_t)left, .right = (std::int32_t)right};
    }

    m_gains = targets;
}

} // namespace source_dsp
