#pragma once

#include "block.hpp"
#include "engine/engine.hpp"
#include "input_history.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace source_dsp
{

// How loud the sound is on its way through an engine effect.
struct SlotLevels
{
    bool operator== (const SlotLevels &) const = default;

    // How much of the input an effect like the reverb leaves in its output, which gets taken back out.
    float dry{};

    // For what's left.
    float gain = 1.0f;

    // Sound runs this much louder through the engine, which is undone after. The engine works in whole numbers, so that keeps quiet tails smooth.
    // Anything above `limit` is clipped first, since the engine makes worse noises when a sound is too loud for it.
    float scale = 1.0f;
    float limit = 32768.0f;
};

// Runs a preset and fades to the next one. The engine has its own fade, but outside the game it jumps and clicks.
class FadingSlot
{
public:
    // Enough for effects without a tail, like filters.
    static constexpr std::size_t DEFAULT_REPLAY_BLOCKS = 8;

    // About a second, for reverbs and echoes.
    static constexpr std::size_t TAIL_REPLAY_BLOCKS = 86;

    // A new preset plays up to `replay_blocks` of the old input before it fades in. This allocates, so never call it on an audio thread.
    FadingSlot(Engine &engine, std::int32_t preset, std::size_t replay_blocks = DEFAULT_REPLAY_BLOCKS);
    ~FadingSlot();

    FadingSlot(const FadingSlot &)             = delete;
    FadingSlot &operator= (const FadingSlot &) = delete;

    auto preset() const noexcept { return m_preset; }

    // The engine only has room for two heavy presets, so wait for a fade to finish before starting another one.
    bool is_fading() const noexcept { return m_previous_slot.has_value(); }

    // Whether a new preset is still playing the old input. Until it's done, the old one is all you hear.
    bool is_replaying() const noexcept { return m_replay.has_value(); }

    // Fades to a preset, even if it's the one that's already running. Pass `sources` when it's a changed version of the old one, so it keeps the
    // echoes and tails. They work like in `Engine::copy_sound`.
    void start(std::int32_t preset, std::optional<SlotLevels> levels = {}, const std::optional<ProcessorOrder> &sources = {});

    // Switches to a preset right away and forgets the old sound.
    void reset(std::int32_t preset, std::optional<SlotLevels> levels = {});

    // Forgets the old sound and keeps the preset and its levels.
    void clear() { reset(m_preset, m_levels); }

    // The same, but for the start of playback. The next sound doesn't fade in, so none of it is lost.
    void restart();

    // Plays some of the old input early, so the next `process` has less left to do. `frame_count` is how much of the next block there is so far. This
    // doesn't change the sound.
    void replay(std::size_t frame_count);

    void process(Block &block);

private:
    void run(std::int32_t slot, const std::optional<SlotLevels> &levels, Block &block);
    void release_previous();

    Engine                     &m_engine;
    std::int32_t                m_preset{};
    std::int32_t                m_slot{};
    std::optional<SlotLevels>   m_levels{};
    std::optional<std::int32_t> m_previous_slot{};
    std::optional<SlotLevels>   m_previous_levels{};
    std::int32_t                m_faded_blocks{};

    InputHistory                        m_history;
    std::size_t                         m_replay_blocks{};
    std::optional<InputHistory::Replay> m_replay{};

    // How many blocks of old input it played since the last `process`.
    std::size_t m_replayed_blocks{};

    // Set when a slot replaces another one without any old input to play, but not for the first, so sound isn't lost at the start of playback.
    bool m_is_fresh{};
};

} // namespace source_dsp
