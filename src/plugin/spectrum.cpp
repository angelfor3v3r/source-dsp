#include "spectrum.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <span>

namespace source_dsp
{

namespace
{

constexpr auto LOWEST_FREQUENCY  = 20.0;
constexpr auto HIGHEST_FREQUENCY = 20000.0;

// Keeps the logarithm of silence finite.
constexpr auto SMALLEST_POWER = 1e-14;

} // namespace

void Spectrum::prepare(double sample_rate)
{
    if (sample_rate == m_sample_rate)
    {
        return;
    }

    // Higher rates need more samples for the same amount of time.
    constexpr std::size_t SMALLEST_SIZE = 4096;

    auto size = SMALLEST_SIZE;
    while (size < MAX_FRAMES && sample_rate > 50000.0 * (double)(size / SMALLEST_SIZE))
    {
        size *= 2;
    }

    m_sample_rate = sample_rate;
    m_transform.init(std::countr_zero(size));
    m_buffer.assign(size, 0.0);
    m_powers.assign(size / 2, 0.0);

    m_window.resize(size);
    for (std::size_t i{}; i < size; ++i)
    {
        // A Hann window halves the level, and so does splitting it between positive and negative frequencies, so make up for both.
        m_window[i] = (1.0 - std::cos(2.0 * std::numbers::pi * (double)i / (double)size)) * 2.0 / (double)size;
    }
}

double Spectrum::position_of(double frequency) noexcept
{
    return std::log(frequency / LOWEST_FREQUENCY) / std::log(HIGHEST_FREQUENCY / LOWEST_FREQUENCY);
}

void Spectrum::analyze(std::span<StereoFrame> frames, std::span<float> levels)
{
    std::ranges::fill(m_powers, 0.0);
    for (auto &&side : {&StereoFrame::left, &StereoFrame::right})
    {
        for (std::size_t i{}; i < m_buffer.size(); ++i)
        {
            m_buffer[i] = (double)(frames[i].*side) * m_window[i];
        }

        // The real and imaginary part of each step are next to each other. The first two numbers aren't a pair, and nothing here needs them.
        auto *bins = m_transform->forward(m_buffer.data());
        for (std::size_t i = 1; i < m_powers.size(); ++i)
        {
            auto real   = bins[i * 2];
            auto other  = bins[i * 2 + 1];
            m_powers[i] = std::max(m_powers[i], real * real + other * other);
        }
    }

    auto bin_at = [&](double position) noexcept
    {
        auto frequency = LOWEST_FREQUENCY * std::pow(HIGHEST_FREQUENCY / LOWEST_FREQUENCY, position);

        return std::min(frequency * (double)m_window.size() / m_sample_rate, (double)(m_powers.size() - 1));
    };

    for (std::size_t i{}; i < levels.size(); ++i)
    {
        // A level at a high pitch covers many bins, and the ones at low pitches share the same few.
        auto first = (std::size_t)std::ceil(bin_at((double)i / (double)levels.size()));
        auto last  = (std::size_t)std::floor(bin_at((double)(i + 1) / (double)levels.size()));
        auto power = SMALLEST_POWER;
        if (first <= last)
        {
            for (auto j = first; j <= last; ++j)
            {
                power = std::max(power, m_powers[j]);
            }
        }
        else
        {
            auto middle  = bin_at(((double)i + 0.5) / (double)levels.size());
            auto below   = std::min((std::size_t)middle, m_powers.size() - 2);
            power       += std::lerp(m_powers[below], m_powers[below + 1], middle - (double)below);
        }

        levels[i] = (float)(10.0 * std::log10(power));
    }
}

} // namespace source_dsp
