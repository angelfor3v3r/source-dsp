#pragma once

#include "engine.hpp"

#include <cstddef>
#include <cstdint>
#include <span>

namespace source_dsp
{

// Plays a preset that doesn't run in the Source engine. It remembers the sound, so every sound needs its own.
class PresetChain
{
public:
    static constexpr std::size_t FRAME_COUNT = 512;

    PresetChain()          = default;
    virtual ~PresetChain() = default;

    PresetChain(const PresetChain &)             = delete;
    PresetChain &operator= (const PresetChain &) = delete;

    virtual void process(std::span<StereoSample, FRAME_COUNT> frames) = 0;
    virtual void restart_random(std::uint32_t seed)                   = 0;

    // Whether it stopped working and only passes the sound through.
    virtual bool is_broken() const noexcept { return false; }

    // Only for `ChainBuilder`, which keeps old chains in a list until it frees them.
    PresetChain *next_returned{};
};

} // namespace source_dsp
