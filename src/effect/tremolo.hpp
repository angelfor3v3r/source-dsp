#pragma once

#include "block.hpp"
#include "effect_unit.hpp"
#include "engine/engine.hpp"

#include <cstdint>

namespace source_dsp
{

// In the order of the engine's own LFO types.
enum class Waveform : std::uint8_t
{
    Sine = 0,
    Triangle,
    Square,
    Saw,
};

// Turns the volume up and down with the engine's LFO. The LFO only makes the wave, so the volume is changed here.
class Tremolo
{
public:
    // `preset` has to be an LFO. This allocates, so never call it on an audio thread.
    Tremolo(Engine &engine, std::int32_t preset) : m_oscillator{engine, preset} {}

    // Does nothing while `depth` is 0.
    void process(Block &block, Waveform waveform, float hertz, float depth);

    // Starts the wave over, for the start of playback.
    void clear();

private:
    EffectUnit m_oscillator;
    float      m_volume{};
    float      m_depth{};
    bool       m_is_at_start = true;
};

} // namespace source_dsp
