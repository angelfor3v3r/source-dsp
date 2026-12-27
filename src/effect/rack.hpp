#pragma once

#include "block.hpp"
#include "effect_order.hpp"
#include "effect_unit.hpp"
#include "engine/engine.hpp"
#include "filter.hpp"
#include "tremolo.hpp"

#include <array>

namespace source_dsp
{

struct RackSettings
{
    bool  has_distortion{};
    float drive_decibels{};
    float distortion_mix{};

    bool  has_pitch{};
    float semitones{};
    float slice_milliseconds = 80.0f; // Shorter ones pull notes out of tune, and longer ones leave gaps.

    bool  has_chorus{};
    float chorus_rate = 1.0f;
    float chorus_mix{};

    bool  has_reverb{};
    float reverb_size = 100.0f; // The longest delay in milliseconds.
    float reverb_decay{};
    float reverb_tone = 6000.0f;
    float reverb_mix{};

    bool  has_gate{};
    float gate_decibels        = -30.0f; // Sounds with a peak above this open the gate. It works from -50 to 0.
    float attack_milliseconds  = 5.0f;
    float release_milliseconds = 100.0f;

    bool       has_filter{};
    FilterKind filter_kind{};
    float      cutoff_hertz = 1000.0f;
    Slope      filter_slope = Slope::Db12;

    bool     has_tremolo{};
    Waveform tremolo_waveform{};
    float    tremolo_rate = 4.0f;
    float    tremolo_depth{};

    bool  has_diffusor{};
    float diffusor_size = 0.5f; // From 0 to 1. The biggest smears a click over about 170 ms.
    float diffusor_mix{};
};

// The preset file of the rack's own engine, one effect per preset.
constexpr auto RACK_PRESETS = R"(
{ 0 LINEAR 1 1 0 0 0 0 { 0 0 0 0 } }
{ 1 LINEAR 1 1 0 0 0 0 { AMP 1 1 1 0 } }
{ 2 LINEAR 1 1 0 0 0 0 { PTC 1 80 5 } }
{ 3 LINEAR 1 1 0 0 0 0 { MDY DLINEAR 20 0 1 LP 12000 0 LO 1 0.1 500 1 } }
{ 4 LINEAR 1 1 0 0 0 0 { RVA 100 30 12 0.9 1 6000 1 } }
{ 5 LINEAR 1 1 0 0 0 0 { EFO -10 5 100 } }
{ 6 LINEAR 1 1 0 0 0 0 { LFO SIN 4 0 1 } }
)";

// Runs the engine's gate, distortion, pitch shifter, filter, chorus, tremolo, diffusor and reverb.
class Rack
{
public:
    // `engine` needs `RACK_PRESETS` and nothing else, since two reverbs take all of its delays and most of its filters. The steep filter and the
    // diffusor run in `delay_engine`, which needs `DELAY_PRESETS`. This allocates, so never call it on an audio thread.
    Rack(Engine &engine, Engine &delay_engine);

    // Runs one of them, in any order. Each needs to run on every block, even when it's off.
    void process(EffectStep step, Block &block, const RackSettings &settings);

    // Forgets the old sound.
    void clear();

private:
    // One for every percent of the decay, up to 99.
    using DryLevels = std::array<float, 100>;

    static DryLevels measure_dry_levels(Engine &engine);

    void process_gate(Block &block, const RackSettings &settings);
    void process_distortion(Block &block, const RackSettings &settings);
    void process_filter(Block &block, const RackSettings &settings);
    void process_reverb(Block &block, const RackSettings &settings);

    // The engine turns its reverb down as the decay goes up, along with the input that it mixes in. It's measured before the units take up all of the
    // engine's delays.
    DryLevels m_dry_levels{};

    EffectUnit m_gate;
    EffectUnit m_distortion;
    EffectUnit m_pitch;
    EffectUnit m_filter;
    EffectUnit m_safe_filter;
    EffectUnit m_chorus;
    Tremolo    m_tremolo;
    EffectUnit m_diffusor;
    EffectUnit m_reverb;
};

} // namespace source_dsp
