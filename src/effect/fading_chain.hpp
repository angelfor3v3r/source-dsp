#pragma once

#include "block.hpp"
#include "chain_builder.hpp"

#include <cstdint>

namespace source_dsp
{

// Runs a preset that doesn't play in the engine and fades to the next one. Without one, you hear what the engine plays.
class FadingChain
{
public:
    // Can be null.
    explicit FadingChain(ChainPointer chain) noexcept;

    bool is_playing() const noexcept { return m_chain != nullptr; }
    bool is_fading() const noexcept { return m_is_fading; }
    bool is_broken() const noexcept { return m_chain != nullptr && m_chain->is_broken(); }

    // Can be null.
    void start(ChainPointer chain) noexcept;

    void restart_random(std::uint32_t seed);

    // `block` is what the engine made out of `input`. A chain only gets `input`, so the engine's preset can't end up in its reverb while they fade.
    void process(Block &block, const Block &input);

private:
    ChainPointer m_chain{};
    ChainPointer m_previous_chain{};
    std::int32_t m_faded_blocks{};
    bool         m_is_fading{};
};

} // namespace source_dsp
