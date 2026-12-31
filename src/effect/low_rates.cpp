#include "low_rates.hpp"

#include "block.hpp"
#include "engine/engine.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>

namespace source_dsp
{

namespace
{

// A lowpass that's 60 dB down at half of the new rate.
template <std::size_t SIZE>
auto make_filter() noexcept
{
    constexpr auto          CENTER = (double)(SIZE - 1) / 2.0;
    std::array<float, SIZE> taps{};
    double                  sum{};
    for (std::size_t i{}; i < SIZE; ++i)
    {
        constexpr auto CUTOFF  = 0.22;
        auto           tap     = lowpass_tap((double)i - CENTER, CUTOFF, CENTER);
        taps[i]                = (float)tap;
        sum                   += tap;
    }

    for (auto &&tap : taps)
    {
        tap /= (float)sum;
    }

    return taps;
}

} // namespace

double lowpass_tap(double position, double cutoff, double half_width) noexcept
{
    auto edge = std::min(std::abs(position) / half_width, 1.0);
    auto sinc = position == 0.0 ? 2.0 * cutoff : std::sin(2.0 * std::numbers::pi * cutoff * position) / (std::numbers::pi * position);

    constexpr auto SHAPE = 6.0;

    return sinc * std::cyl_bessel_i(0.0, SHAPE * std::sqrt(1.0 - edge * edge));
}

void LowRates::lower(const Block &block, std::span<StereoSample, KHZ11_FRAMES> khz11, std::span<StereoSample, KHZ22_FRAMES> khz22)
{
    m_second_halver.process(lower(block, khz22), khz11);
}

std::array<StereoSample, LowRates::KHZ22_FRAMES> LowRates::lower(const Block &block, std::span<StereoSample, KHZ22_FRAMES> khz22)
{
    std::array<StereoSample, KHZ22_FRAMES> half{};
    m_first_halver.process(block, half);

    // This goes through one filter less than the 11.025 kHz sound, so make up for the time. Otherwise, changing the rate would shift the sound.
    auto position = std::ranges::copy(m_padding, khz22.begin()).out;
    std::copy(half.begin(), half.end() - FILTER_CENTER, position);
    std::copy(half.end() - FILTER_CENTER, half.end(), m_padding.begin());

    return half;
}

void LowRates::raise(Engine &engine, Block &block, SoundRate rate)
{
    if (rate == SoundRate::Khz11)
    {
        engine.upsample(std::span{block}.first(BLOCK_FRAMES / 2), m_upsample_memories[0]);
    }

    engine.upsample(block, m_upsample_memories[(std::size_t)rate + 1]);
}

void LowRates::RateHalver::process(std::span<const StereoSample> input, std::span<StereoSample> output)
{
    std::array<StereoSample, FILTER_TAPS - 1 + BLOCK_FRAMES> buffer{};
    std::ranges::copy(input, std::ranges::copy(m_history, buffer.begin()).out);

    static const auto TAPS = make_filter<FILTER_TAPS>();
    for (std::size_t i{}; i < output.size(); ++i)
    {
        // The game puts the new samples in front of the old ones when it doubles the rate, so keep the second one of each pair.
        auto *oldest = &buffer[i * 2 + 1];
        float left{};
        float right{};
        for (std::size_t j{}; j < FILTER_TAPS; ++j)
        {
            left  += (float)oldest[j].left * TAPS[j];
            right += (float)oldest[j].right * TAPS[j];
        }

        output[i] = {.left = (std::int32_t)std::lround(left), .right = (std::int32_t)std::lround(right)};
    }

    std::copy_n(buffer.begin() + (std::ptrdiff_t)input.size(), m_history.size(), m_history.begin());
}

} // namespace source_dsp
