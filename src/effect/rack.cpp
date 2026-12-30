#include "rack.hpp"

#include "block.hpp"
#include "delay.hpp"
#include "effect_order.hpp"
#include "effect_unit.hpp"
#include "engine/engine.hpp"
#include "fading_slot.hpp"
#include "filter.hpp"
#include "utility.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace source_dsp
{

namespace
{

constexpr std::int32_t DISTORTION_PRESET = 1;
constexpr std::int32_t PITCH_PRESET      = 2;
constexpr std::int32_t CHORUS_PRESET     = 3;
constexpr std::int32_t REVERB_PRESET     = 4;
constexpr std::int32_t GATE_PRESET       = 5;
constexpr std::int32_t LFO_PRESET        = 6;

constexpr std::int32_t DISTORTION_GAIN      = 0;
constexpr std::int32_t DISTORTION_THRESHOLD = 1;
constexpr std::int32_t PITCH_RATIO          = 0;
constexpr std::int32_t PITCH_SLICE          = 1;
constexpr std::int32_t CHORUS_RATE          = 8;
constexpr std::int32_t REVERB_LONGEST       = 0;
constexpr std::int32_t REVERB_SHORTEST      = 1;
constexpr std::int32_t REVERB_FEEDBACK      = 3;
constexpr std::int32_t REVERB_CUTOFF        = 5;
constexpr std::int32_t GATE_THRESHOLD       = 0;
constexpr std::int32_t GATE_ATTACK          = 1;
constexpr std::int32_t GATE_RELEASE         = 2;
constexpr std::int32_t DIFFUSOR_SIZE        = 0;

} // namespace

Rack::Rack(Engine &engine, Engine &delay_engine) :
    m_dry_levels{measure_dry_levels(engine)}, m_gate{engine, GATE_PRESET}, m_distortion{engine, DISTORTION_PRESET}, m_pitch{engine, PITCH_PRESET},
    m_filter{delay_engine, RACK_FILTER_PRESET}, m_safe_filter{delay_engine, RACK_FILTER_PRESET}, m_chorus{engine, CHORUS_PRESET, MixMode::KeepLevel},
    m_tremolo{engine, LFO_PRESET}, m_diffusor{delay_engine, RACK_DIFFUSOR_PRESET, MixMode::Diffusor, DIFFUSOR_REPLAY_BLOCKS},
    m_reverb{engine, REVERB_PRESET, MixMode::KeepLevel, FadingSlot::TAIL_REPLAY_BLOCKS}
{}

Rack::DryLevels Rack::measure_dry_levels(Engine &engine)
{
    constexpr std::int32_t IMPULSE = 1 << 17;
    DryLevels              levels{};
    for (std::size_t i{}; i < levels.size(); ++i)
    {
        engine.set_parameter(REVERB_PRESET, 0, REVERB_FEEDBACK, (float)i / 100.0f);

        // The reverb itself comes later, so the first frame is only the input.
        Block block{};
        block[0]  = {.left = IMPULSE, .right = IMPULSE};
        auto slot = engine.allocate(REVERB_PRESET);
        engine.process(slot, block);
        engine.release(slot);
        levels[i] = (float)block[0].left / IMPULSE;
    }

    return levels;
}

void Rack::process(EffectStep step, Block &block, const RackSettings &settings)
{
    switch (step)
    {
    case EffectStep::Gate:
    {
        process_gate(block, settings);

        break;
    }

    case EffectStep::Distortion:
    {
        process_distortion(block, settings);

        break;
    }

    case EffectStep::Pitch:
    {
        m_pitch.process(
            block,
            {{{.parameter = PITCH_RATIO, .value = std::exp2(settings.semitones / 12.0f)},
              {.parameter = PITCH_SLICE, .value = settings.slice_milliseconds}}},
            settings.has_pitch ? 1.0f : 0.0f
        );

        break;
    }

    case EffectStep::Filter:
    {
        process_filter(block, settings);

        break;
    }

    case EffectStep::Chorus:
    {
        m_chorus.process(
            block, {{{.parameter = CHORUS_RATE, .value = settings.chorus_rate}}}, settings.has_chorus ? settings.chorus_mix * CHORUS_FULL_MIX : 0.0f
        );

        break;
    }

    case EffectStep::Tremolo:
    {
        m_tremolo.process(block, settings.tremolo_waveform, settings.tremolo_rate, settings.has_tremolo ? settings.tremolo_depth : 0.0f);

        break;
    }

    case EffectStep::Diffusor:
    {
        m_diffusor.process(
            block, {{{.parameter = DIFFUSOR_SIZE, .value = settings.diffusor_size}}}, settings.has_diffusor ? settings.diffusor_mix : 0.0f
        );

        break;
    }

    case EffectStep::Reverb:
    {
        process_reverb(block, settings);

        break;
    }

    default: break;
    }
}

void Rack::clear()
{
    m_gate.clear();
    m_distortion.clear();
    m_pitch.clear();
    m_filter.clear();
    m_safe_filter.clear();
    m_chorus.clear();
    m_tremolo.clear();
    m_diffusor.clear();
    m_reverb.clear();
}

void Rack::process_distortion(Block &block, const RackSettings &settings)
{
    // The engine clips at the threshold first, so half of the drive is added back to keep the level close.
    auto threshold = to_linear(-settings.drive_decibels);
    auto gain      = to_linear(settings.drive_decibels / 2.0f);
    m_distortion.process(
        block,
        {{{.parameter = DISTORTION_GAIN, .value = gain}, {.parameter = DISTORTION_THRESHOLD, .value = threshold}}},
        settings.has_distortion ? settings.distortion_mix : 0.0f
    );
}

void Rack::process_filter(Block &block, const RackSettings &settings)
{
    auto filter      = filter_values(settings.filter_kind, settings.filter_slope, settings.cutoff_hertz);
    auto filter_mix  = settings.has_filter ? 1.0f : 0.0f;
    auto safe_levels = filter_levels(settings.filter_kind, settings.cutoff_hertz);
    auto safe        = block;
    m_filter.process(block, filter, filter_mix);
    m_safe_filter.process(safe, filter, filter_mix, safe_levels);
    replace_overflows(block, safe, safe_levels);
}

void Rack::process_gate(Block &block, const RackSettings &settings)
{
    // The engine compares the average of the sound with its threshold, and only opens once it's `OPENING_OFFSET` above it. That's too much for quiet
    // sounds, so they run louder through the gate, up to what still fits at full scale.
    constexpr auto SINE_AVERAGE   = 20861.0f;
    constexpr auto OPENING_OFFSET = 1100.0f;
    constexpr auto BEST_LEVEL     = 11500.0f;
    constexpr auto LARGEST_SCALE  = 32.0f;
    constexpr auto ENGINE_LIMIT   = 1048576.0f;

    auto level     = SINE_AVERAGE * to_linear(settings.gate_decibels);
    auto scale     = std::min(BEST_LEVEL / level, LARGEST_SCALE);
    auto threshold = to_decibels((level * scale - OPENING_OFFSET) / SAMPLE_SCALE);
    m_gate.process(
        block,
        {{{.parameter = GATE_THRESHOLD, .value = threshold},
          {.parameter = GATE_ATTACK, .value = settings.attack_milliseconds},
          {.parameter = GATE_RELEASE, .value = settings.release_milliseconds}}},
        settings.has_gate ? 1.0f : 0.0f,
        SlotLevels{.dry = 0.0f, .gain = 1.0f, .scale = scale, .limit = ENGINE_LIMIT / scale}
    );
}

void Rack::process_reverb(Block &block, const RackSettings &settings)
{
    // The reverb is about 20 dB quieter than its input, and quieter still at a short decay. A long decay adds up on long sounds but not on short
    // ones, so this lands between the two. The dry levels are only known for whole percents, so the engine has to get one too.
    auto percent = std::lround(settings.reverb_decay * 100.0f);
    auto decay   = (float)percent / 100.0f;
    auto boost   = std::min(8.0f * std::pow(1.0f - decay * decay, 0.25f) / decay, 16.0f);
    auto dry     = m_dry_levels[(std::size_t)percent];

    // A steady note adds up more at a long decay, so the engine clips sooner. This is as loud as the worst notes can go. Past 93%, that would be
    // below full scale, but quiet tails get rough down there, so only loud notes at the longest decays can clip.
    auto scale = std::max(14.0f * (1.0f - decay), 1.0f);
    m_reverb.process(
        block,
        {{
            {.parameter = REVERB_LONGEST, .value = settings.reverb_size},
            {.parameter = REVERB_SHORTEST, .value = settings.reverb_size * 0.3f},
            {.parameter = REVERB_FEEDBACK, .value = decay},
            {.parameter = REVERB_CUTOFF, .value = settings.reverb_tone},
        }},
        settings.has_reverb ? settings.reverb_mix : 0.0f,
        SlotLevels{.dry = dry, .gain = boost / dry, .scale = scale}
    );
}

} // namespace source_dsp
