#pragma once

#include "engine/engine.hpp"
#include "utility.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace source_dsp
{

constexpr std::size_t BLOCK_FRAMES = 512;

using Block = std::array<StereoSample, BLOCK_FRAMES>;

// For a change that takes a whole block, returns how much of it is done by this frame. It's 1 at the last frame.
constexpr auto block_progress(std::size_t frame) noexcept
{
    return (float)(frame + 1) / BLOCK_FRAMES;
}

inline StereoSample amplify(StereoSample frame, float gain) noexcept
{
    return {.left = (std::int32_t)((float)frame.left * gain), .right = (std::int32_t)((float)frame.right * gain)};
}

// An amount of 0 is all `from`, and 1 is all `to`.
inline StereoSample blend(StereoSample from, StereoSample to, float amount) noexcept
{
    return {
        .left  = (std::int32_t)std::lerp((float)from.left, (float)to.left, amount),
        .right = (std::int32_t)std::lerp((float)from.right, (float)to.right, amount),
    };
}

// One frame of noise, up to `level`.
inline StereoSample make_noise_frame(Random &random, std::int32_t level)
{
    return {.left = random.next(-level, level), .right = random.next(-level, level)};
}

inline void fade_in(Block &block) noexcept
{
    for (std::size_t i{}; i < BLOCK_FRAMES; ++i)
    {
        block[i] = amplify(block[i], block_progress(i));
    }
}

// About 46 ms.
constexpr std::int32_t FADE_BLOCKS = 4;

// Runs one block of a fade from `previous` to `block`.
inline void cross_fade(const Block &previous, Block &block, std::int32_t faded_blocks) noexcept
{
    for (std::size_t i{}; i < BLOCK_FRAMES; ++i)
    {
        block[i] = blend(previous[i], block[i], ((float)faded_blocks + block_progress(i)) / FADE_BLOCKS);
    }
}

// Rounds a frame like a sound file with this many bits. With 16, nothing changes.
inline StereoSample round_to_bits(StereoSample frame, std::int32_t bits) noexcept
{
    auto size  = (float)(1 << (16 - bits));
    auto round = [size](std::int32_t sample) noexcept { return (std::int32_t)(std::round((float)sample / size) * size); };

    return {.left = round(frame.left), .right = round(frame.right)};
}

} // namespace source_dsp
