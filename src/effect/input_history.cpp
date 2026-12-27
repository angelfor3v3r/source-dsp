#include "input_history.hpp"

#include "block.hpp"

#include <algorithm>
#include <cstddef>

namespace source_dsp
{

void InputHistory::push(const Block &block) noexcept
{
    auto end                        = m_end.load();
    m_blocks[end % m_blocks.size()] = block;
    m_end.store(end + 1);
}

InputHistory::Replay InputHistory::replay(std::size_t block_count) const noexcept
{
    auto start = m_start.load();
    auto end   = m_end.load();
    auto first = std::max(start, end - std::min(end, block_count));

    // In the middle of a sound, the jump at the start would be heard in the echoes.
    return {.next = first, .fades_in = first != start};
}

Block InputHistory::take(Replay &replay) const noexcept
{
    auto block = m_blocks[replay.next % m_blocks.size()];
    if (replay.fades_in)
    {
        fade_in(block);
        replay.fades_in = false;
    }

    ++replay.next;

    return block;
}

} // namespace source_dsp
