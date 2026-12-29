#pragma once

#include "block.hpp"
#include "engine/engine.hpp"
#include "low_rates.hpp"

#include <array>
#include <cstdint>

namespace source_dsp
{

struct QualitySettings
{
    bool         is_on{};
    SoundRate    rate{};
    std::int32_t bits = 16;

    // Half-Life only plays mono sound files.
    bool is_mono{};
};

// Makes the input sound like a low quality sound file in the game.
class Quality
{
public:
    // Starts from silence with `settings`, without a fade.
    Quality(Engine &engine, const QualitySettings &settings) noexcept;

    // How late the sound is in 44.1 kHz samples.
    static auto delay_frames(const QualitySettings &settings) noexcept
    {
        return settings.is_on && settings.rate != SoundRate::Khz44 ? LowRates::DELAY_FRAMES : 0;
    }

    void process(Block &block, const QualitySettings &settings);

    // Forgets the old sound.
    void clear() noexcept { m_state = {}; }

private:
    struct State
    {
        LowRates rates{};
        bool     is_filled{};
    };

    Engine &m_engine;
    State   m_state{};

    // One for each `SoundRate`.
    std::array<float, 3> m_gains{};

    // How much of the sound is mono, from 0 to 1.
    float m_mono{};
};

} // namespace source_dsp
