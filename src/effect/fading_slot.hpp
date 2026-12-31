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

    // Fades to a preset, even if it's the one that's already running. Pass `sources` when it's a changed version of the old one, so it keeps the
    // echoes and tails. They work like in `Engine::copy_sound`.
    void start(std::int32_t preset, std::optional<SlotLevels> levels = {}, const std::optional<ProcessorOrder> &sources = {});

    // Switches to a preset right away and forgets the old sound. The next sound fades in, but at the start of playback it shouldn't, so none of it is
    // lost.
    void reset(std::int32_t preset, std::optional<SlotLevels> levels = {}, bool fades_in = true);

    // Like `reset`, but the preset plays what `remember` got first, as if it had been on already. This plays all of it at once, so it's only for
    // short replays.
    void restart(std::int32_t preset, std::optional<SlotLevels> levels = {});

    // Ends a fade and keeps the old input. Nothing plays until `reset` or `restart`.
    void stop();

    // Takes the input while nothing plays, instead of `process`.
    void remember(const Block &block) noexcept { m_history.push(block); }

    // Forgets the old input, so `restart` doesn't play it.
    void forget_input() noexcept { m_history.clear(); }

    // Plays some of the old input early, so the next `process` has less left to do. `frame_count` is how much of the next block there is so far. This
    // doesn't change the sound.
    void replay(std::size_t frame_count);

    void process(Block &block);

private:
    void run(std::int32_t slot, const std::optional<SlotLevels> &levels, Block &block);
    void release_previous();

    // How much louder the sound is in the new slot than in the old one.
    float volume_change() const noexcept;

    // Copies what's still ringing in the old slot to the new one. Returns whether there was anything.
    bool copy_sound(bool has_replayed);

    Engine                     &m_engine;
    std::int32_t                m_preset{};
    std::int32_t                m_slot{};
    std::optional<SlotLevels>   m_levels{};
    std::optional<std::int32_t> m_previous_slot{};
    std::optional<SlotLevels>   m_previous_levels{};
    std::int32_t                m_faded_blocks{};

    // Which effects of the old slot the ones in the new slot continue.
    std::optional<ProcessorOrder> m_sources{};

    // Whether the sound inside of the effects also fades.
    bool m_fades_inside{};

    InputHistory                        m_history;
    std::size_t                         m_replay_blocks{};
    std::optional<InputHistory::Replay> m_replay{};

    // How many blocks of old input it played since the last `process`.
    std::size_t m_replayed_blocks{};

    // Fades the next block in. Set when a slot replaces another one without any old input to play, but not at the start of playback, where that would
    // make the first note quieter.
    bool m_is_fresh{};
};

} // namespace source_dsp
