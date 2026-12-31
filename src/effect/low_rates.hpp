#pragma once

#include "block.hpp"
#include "engine/engine.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace source_dsp
{

// The sample rates that the games store sounds at, which are 11.025, 22.05 and 44.1 kHz.
enum class SoundRate : std::uint8_t
{
    Khz11 = 0,
    Khz22,
    Khz44,
};

// Returns one value of a lowpass filter that's 60 dB down past its edge. The position is in samples from the middle of the filter, and the cutoff is
// a fraction of the sample rate. Divide the values by their sum to keep the sound's level.
double lowpass_tap(double position, double cutoff, double half_width) noexcept;

// Takes sound down to the two lower rates, and brings it back up like the game does.
class LowRates
{
    static constexpr std::size_t FILTER_TAPS   = 63;
    static constexpr std::size_t FILTER_CENTER = FILTER_TAPS / 2;

public:
    // How late the sound is at both rates, because of the filters that take out what a lower rate can't store.
    static constexpr std::size_t DELAY_FRAMES = FILTER_CENTER * 3;

    static constexpr std::size_t KHZ11_FRAMES = BLOCK_FRAMES / 4;
    static constexpr std::size_t KHZ22_FRAMES = BLOCK_FRAMES / 2;

    void lower(const Block &block, std::span<StereoSample, KHZ11_FRAMES> khz11, std::span<StereoSample, KHZ22_FRAMES> khz22);

    // Only makes the 22.05 kHz sound. Returns it from before it was moved to be as late as the 11.025 kHz one.
    std::array<StereoSample, KHZ22_FRAMES> lower(const Block &block, std::span<StereoSample, KHZ22_FRAMES> khz22);

    // The low rate sound starts out at the front of the block, and fills the whole block afterwards. `rate` can't be `Khz44`.
    void raise(Engine &engine, Block &block, SoundRate rate);

private:
    // Halves the sample rate, like someone making the sound file would.
    class RateHalver
    {
    public:
        // `output` is half as long as `input`.
        void process(std::span<const StereoSample> input, std::span<StereoSample> output);

    private:
        std::array<StereoSample, FILTER_TAPS - 1> m_history{};
    };

    RateHalver                              m_first_halver{};
    RateHalver                              m_second_halver{};
    std::array<StereoSample, FILTER_CENTER> m_padding{};

    // One for 11.025 to 22.05 kHz, then one per rate for the step up to 44.1 kHz.
    std::array<Engine::UpsampleMemory, 3> m_upsample_memories{};
};

} // namespace source_dsp
