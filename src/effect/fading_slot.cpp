#include "fading_slot.hpp"

#include "block.hpp"
#include "engine/engine.hpp"
#include "input_history.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace source_dsp
{

namespace
{

// How many blocks of old input a new preset plays during each block, so the audio thread never has to do all of it at once.
constexpr std::size_t REPLAY_SPEED = 8;

} // namespace

FadingSlot::FadingSlot(Engine &engine, std::int32_t preset, std::size_t replay_blocks) :
    // A long replay starts one block late. Without room for one more, that block would replace the oldest one it needs.
    m_engine{engine}, m_preset{preset}, m_slot{engine.allocate(preset)}, m_history{replay_blocks + 1}, m_replay_blocks{replay_blocks}
{}

FadingSlot::~FadingSlot() // NOLINT(bugprone-exception-escape)
{
    // This only reads the old slot when there is one, so it can't throw.
    release_previous();
    m_engine.release(m_slot);
}

void FadingSlot::start(std::int32_t preset, std::optional<SlotLevels> levels, const std::optional<ProcessorOrder> &sources)
{
    release_previous();
    m_previous_slot   = m_slot;
    m_previous_levels = m_levels;
    m_slot            = m_engine.allocate(preset);
    m_levels          = levels;
    m_preset          = preset;
    m_faded_blocks    = 0;

    m_sources = sources;

    // Copied echoes only fit to a sound that's still playing if the delays are the same. Otherwise, that needs a replay first. If only echoes are
    // left, there's nothing to replay.
    m_fades_inside = m_sources && m_engine.fits_exactly(m_previous_slot.value(), m_slot, m_sources.value());
    if (m_sources && (m_fades_inside || m_history.is_silent(m_replay_blocks)) && copy_sound(false))
    {
        m_replay.reset();
        m_is_fresh = false;

        return;
    }

    m_fades_inside = false;
    if (preset == 0)
    {
        // It only lets the sound through, so there's nothing to replay.
        m_replay.reset();
        m_is_fresh = false;

        return;
    }

    m_replay   = m_history.replay(m_replay_blocks);
    m_is_fresh = m_history.is_done(m_replay.value());

    // Starting a preset is slow already, so a long replay waits for the next block.
    m_replayed_blocks = m_history.remaining(m_replay.value()) > REPLAY_SPEED ? REPLAY_SPEED : 0;
}

void FadingSlot::reset(std::int32_t preset, std::optional<SlotLevels> levels, bool fades_in)
{
    release_previous();
    m_engine.release(m_slot);
    m_slot     = m_engine.allocate(preset);
    m_levels   = levels;
    m_preset   = preset;
    m_is_fresh = fades_in;
    m_replay.reset();
    m_history.clear();
}

void FadingSlot::restart(std::int32_t preset, std::optional<SlotLevels> levels)
{
    release_previous();
    m_engine.release(m_slot);
    m_slot     = m_engine.allocate(preset);
    m_levels   = levels;
    m_preset   = preset;
    m_is_fresh = m_history.is_silent(m_replay_blocks);
    m_replay.reset();
    if (m_is_fresh)
    {
        return;
    }

    auto replay = m_history.replay(m_replay_blocks);
    while (!m_history.is_done(replay))
    {
        auto old_input = m_history.take(replay);
        run(m_slot, m_levels, old_input);
    }
}

void FadingSlot::stop()
{
    release_previous();
    m_replay.reset();
}

float FadingSlot::volume_change() const noexcept
{
    auto scale = [](const std::optional<SlotLevels> &value) noexcept { return value ? value->scale : 1.0f; };

    return scale(m_levels) / scale(m_previous_levels);
}

bool FadingSlot::copy_sound(bool has_replayed)
{
    return m_engine.copy_sound(m_previous_slot.value(), m_slot, m_sources.value(), volume_change(), has_replayed);
}

void FadingSlot::replay(std::size_t frame_count)
{
    auto block_count = REPLAY_SPEED * frame_count / BLOCK_FRAMES;
    for (; m_replay && m_replayed_blocks < block_count && !m_history.is_done(m_replay.value()); ++m_replayed_blocks)
    {
        auto old_input = m_history.take(m_replay.value());
        run(m_slot, m_levels, old_input);
    }
}

void FadingSlot::process(Block &block)
{
    auto input = block;
    if (m_replay)
    {
        replay(BLOCK_FRAMES);
        m_replayed_blocks = 0;

        if (!m_history.is_done(m_replay.value()))
        {
            run(m_previous_slot.value(), m_previous_levels, block);
            m_history.push(input);

            return;
        }

        m_replay.reset();

        if (m_sources)
        {
            // The old sound can have echoes from before the replay. If there are none, it doesn't copy anything.
            copy_sound(true);
        }
    }

    m_history.push(input);

    if (m_is_fresh)
    {
        // A delay plays the start of its input after the fade is over, so a jump there would be heard. Fade the input in as well.
        fade_in(block);
        m_is_fresh = false;
    }

    if (!m_previous_slot)
    {
        run(m_slot, m_levels, block);

        return;
    }

    run(m_previous_slot.value(), m_previous_levels, input);
    run(m_slot, m_levels, block);
    cross_fade(input, block, m_faded_blocks);
    ++m_faded_blocks;
    if (m_fades_inside)
    {
        auto end = (float)m_faded_blocks / FADE_BLOCKS;
        m_engine.fade_sound(m_previous_slot.value(), m_slot, volume_change(), BLOCK_FRAMES, end - 1.0f / FADE_BLOCKS, end);
    }

    if (m_faded_blocks == FADE_BLOCKS)
    {
        release_previous();
    }
}

void FadingSlot::run(std::int32_t slot, const std::optional<SlotLevels> &levels, Block &block)
{
    if (!levels)
    {
        m_engine.process(slot, block);

        return;
    }

    auto scale = [&](std::int32_t sample) { return (std::int32_t)(std::clamp((float)sample, -levels->limit, levels->limit) * levels->scale); };
    for (auto &&frame : block)
    {
        frame = {.left = scale(frame.left), .right = scale(frame.right)};
    }

    auto input = block;
    m_engine.process(slot, block);

    auto gain = levels->gain / levels->scale;
    for (std::size_t i{}; i < BLOCK_FRAMES; ++i)
    {
        block[i].left  = (std::int32_t)(((float)block[i].left - (float)input[i].left * levels->dry) * gain);
        block[i].right = (std::int32_t)(((float)block[i].right - (float)input[i].right * levels->dry) * gain);
    }
}

void FadingSlot::release_previous()
{
    if (m_previous_slot)
    {
        m_engine.release(m_previous_slot.value());
        m_previous_slot.reset();
    }
}

} // namespace source_dsp
