#pragma once

#include "block.hpp"
#include "engine/engine.hpp"
#include "fading_slot.hpp"
#include "utility.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace source_dsp
{

// The engine's chorus is strongest when half of the sound is left alone.
constexpr auto CHORUS_FULL_MIX = 0.5f;

enum class MixMode : std::uint8_t
{
    Plain = 0,

    // For effects that sound different enough from their input that mixing the two makes both quieter.
    KeepLevel,

    // Like `KeepLevel`, but for the engine's diffusor, which also cancels some of the input.
    Diffusor,
};

// How much a mix has to be turned up to keep its level.
inline auto mix_gain(MixMode mode, float mix) noexcept
{
    // The input comes out of each of the diffusor's three stages upside down and at 0.7 of its level.
    constexpr auto DIFFUSOR_DIRECT = -0.7f * 0.7f * 0.7f;

    if (mode == MixMode::Plain)
    {
        return 1.0f;
    }

    auto shared = mode == MixMode::Diffusor ? DIFFUSOR_DIRECT : 0.0f;
    auto dry    = 1.0f - mix;

    return 1.0f / std::sqrt(mix * mix + dry * dry + 2.0f * shared * mix * dry);
}

// Clipping makes the sound quieter, so half of the drive is added back.
inline auto drive_gain(float decibels) noexcept
{
    return to_linear(decibels / 2.0f);
}

// For the diffusor, which smears a sound over up to 170 ms.
constexpr std::size_t DIFFUSOR_REPLAY_BLOCKS = 16;

// One engine effect with settings that can change while it runs, and a mix.
class EffectUnit
{
    static constexpr std::int32_t UNUSED = -1;

public:
    // One engine parameter and the value it should have. Effects with fewer than five leave the rest unused.
    struct Value
    {
        bool operator== (const Value &) const = default;

        std::int32_t parameter = UNUSED;
        float        value{};
    };

    using Values = std::array<Value, 5>;

    // This allocates, so never call it on an audio thread.
    EffectUnit(
        Engine &engine, std::int32_t preset, MixMode mix_mode = MixMode::Plain, std::size_t replay_blocks = FadingSlot::DEFAULT_REPLAY_BLOCKS
    ) : m_engine{engine}, m_slot{engine, preset, replay_blocks}, m_mix_mode{mix_mode}, m_has_tail{replay_blocks >= FadingSlot::TAIL_REPLAY_BLOCKS}
    {}

    // Leaves the sound alone while `mix` is 0. The mixing happens here, so changing it doesn't restart the engine's effect. The first call after
    // `clear` starts right at `mix`, and later ones fade to it.
    void process(Block &block, const Values &values, float mix, std::optional<SlotLevels> levels = {});

    // Forgets the old sound, for the start of playback.
    void clear();

private:
    void forget();

    Engine                   &m_engine;
    FadingSlot                m_slot;
    MixMode                   m_mix_mode{};
    bool                      m_has_tail{};
    Values                    m_values{};
    std::optional<SlotLevels> m_levels{};
    float                     m_mix{};
    bool                      m_has_run{};
    bool                      m_is_at_start = true;
};

// The values of the engine's amplifier for this much drive.
inline EffectUnit::Values drive_values(float decibels) noexcept
{
    constexpr std::int32_t GAIN      = 0;
    constexpr std::int32_t THRESHOLD = 1;

    return {{{.parameter = GAIN, .value = drive_gain(decibels)}, {.parameter = THRESHOLD, .value = to_linear(-decibels)}}};
}

} // namespace source_dsp
