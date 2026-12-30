#pragma once

#include <CDSPRealFFT.h>

#include <cstddef>
#include <span>
#include <vector>

namespace source_dsp
{

struct StereoFrame
{
    float left{};
    float right{};
};

// Finds how loud each pitch is, from 20 Hz to 20 kHz.
class Spectrum
{
public:
    void prepare(double sample_rate);

    // The most that `analyze` ever needs, which is enough for 384 kHz.
    static constexpr std::size_t MAX_FRAMES = 32768;

    // How many frames `analyze` needs, which is about 85 ms.
    auto frame_count() const noexcept { return m_window.size(); }

    // Fills `levels` from low to high, evenly spaced by pitch. A sine at full scale is 0 dB, and the louder side counts.
    void analyze(std::span<StereoFrame> frames, std::span<float> levels);

    // Where a frequency is in the levels, from 0 to 1.
    static double position_of(double frequency) noexcept;

private:
    double                 m_sample_rate{};
    r8b::CDSPRealFFTKeeper m_transform{};
    std::vector<double>    m_window{};
    std::vector<double>    m_buffer{};
    std::vector<double>    m_powers{};
};

} // namespace source_dsp
