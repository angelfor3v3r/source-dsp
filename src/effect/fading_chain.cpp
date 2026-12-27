#include "fading_chain.hpp"

#include "block.hpp"
#include "chain_builder.hpp"
#include "engine/preset_chain.hpp"

#include <cstdint>
#include <utility>

namespace source_dsp
{

static_assert(BLOCK_FRAMES == PresetChain::FRAME_COUNT);

FadingChain::FadingChain(ChainPointer chain) noexcept : m_chain{std::move(chain)} {}

void FadingChain::start(ChainPointer chain) noexcept
{
    m_previous_chain = std::exchange(m_chain, std::move(chain));
    m_faded_blocks   = 0;
    m_is_fading      = true;
}

void FadingChain::restart_random(std::uint32_t seed)
{
    for (auto &&chain : {m_chain.get(), m_previous_chain.get()})
    {
        if (chain != nullptr)
        {
            chain->restart_random(seed);
        }
    }
}

void FadingChain::process(Block &block)
{
    if (!m_is_fading)
    {
        if (m_chain != nullptr)
        {
            m_chain->process(block);
        }

        return;
    }

    auto previous = block;
    if (m_previous_chain != nullptr)
    {
        m_previous_chain->process(previous);
    }

    if (m_chain != nullptr)
    {
        m_chain->process(block);
    }

    cross_fade(previous, block, m_faded_blocks);
    ++m_faded_blocks;
    if (m_faded_blocks == FADE_BLOCKS)
    {
        m_previous_chain = nullptr;
        m_is_fading      = false;
    }
}

} // namespace source_dsp
