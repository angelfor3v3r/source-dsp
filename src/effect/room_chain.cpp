#include "room_chain.hpp"

#include "block.hpp"
#include "engine/engine.hpp"
#include "engine/preset_chain.hpp"
#include "engine/room_process.hpp"
#include "goldsrc_helper/protocol.hpp"
#include "low_rates.hpp"
#include "utility.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>

namespace source_dsp
{

namespace
{

// A part of a room, with the places of its values in `RoomValues`. The first one turns it off at 0.
struct RoomPart
{
    ProcessorType              type{};
    std::array<std::size_t, 3> values{};
    std::size_t                value_count{};

    // One of `values` that the game only compares with 0.
    std::size_t switch_value{};
};

// Past the last of a part's values, for one that no value turns off.
constexpr std::size_t NO_SWITCH = 3;

// In the order that the game runs them.
constexpr auto ROOM_PARTS = std::to_array<RoomPart>({
    {.type = ProcessorType::RoomLowpass, .values = {0}, .value_count = 1, .switch_value = 0},
    {.type = ProcessorType::RoomWobble, .values = {1}, .value_count = 1, .switch_value = 0},
    {.type = ProcessorType::RoomReverb, .values = {2, 3, 4}, .value_count = 3, .switch_value = 2},
    {.type = ProcessorType::RoomDelay, .values = {5, 6, 7}, .value_count = 3, .switch_value = 2},
    {.type = ProcessorType::RoomStereo, .values = {8}, .value_count = 1, .switch_value = NO_SWITCH},
});

static_assert(RoomChain::FRAME_COUNT == BLOCK_FRAMES);
static_assert(RoomProcess::FRAME_COUNT == LowRates::KHZ22_FRAMES);

} // namespace

EnginePreset to_effects(const RoomValues &values) noexcept
{
    EnginePreset effects{.limit = ROOM_PARTS.size(), .is_one_of_each = true};
    std::size_t  count{};
    for (auto &&part : ROOM_PARTS)
    {
        if (values[part.values[0]] == 0.0f)
        {
            continue;
        }

        effects.types[count] = part.type;

        for (std::size_t i{}; i < part.value_count; ++i)
        {
            auto value                          = values[part.values[i]];
            effects.values.processors[count][i] = i == part.switch_value && value != 0.0f ? 1.0f : value;
        }

        ++count;
    }

    return effects;
}

RoomValues to_room_values(const EnginePreset &effects)
{
    RoomValues values{};
    for (std::size_t i{}; i < effects.types.size(); ++i)
    {
        auto part = std::ranges::find(ROOM_PARTS, effects.types[i], &RoomPart::type);
        if (part == ROOM_PARTS.end() || effects.values.is_off[i])
        {
            continue;
        }

        for (std::size_t j{}; j < part->value_count; ++j)
        {
            values[part->values[j]] = effects.values.processors[i][j];
        }
    }

    return values;
}

bool try_room(RoomProcess &process, const RoomValues &values, std::span<StereoSample> frames) noexcept
{
    bool works = process.reset(values, DEFAULT_SEED);
    for (std::size_t i{}; works && i + RoomProcess::FRAME_COUNT <= frames.size(); i += RoomProcess::FRAME_COUNT)
    {
        works = process.process(frames.subspan(i).first<RoomProcess::FRAME_COUNT>());
    }

    return works;
}

RoomChain::RoomChain(Engine &engine, RoomSlot &slot) noexcept : m_engine{engine}, m_slot{slot}
{
    m_slot.is_used.store(true);
}

RoomChain::~RoomChain()
{
    m_slot.is_used.store(false);
}

void RoomChain::process(std::span<StereoSample, FRAME_COUNT> frames)
{
    Block khz22{};
    auto  room_frames = std::span{khz22}.first<LowRates::KHZ22_FRAMES>();

    Block block{};
    std::ranges::copy(frames, block.begin());

    std::array<StereoSample, LowRates::KHZ11_FRAMES> khz11{};
    m_rates.lower(block, khz11, room_frames);

    if (!m_slot.process->process(room_frames))
    {
        return;
    }

    m_rates.raise(m_engine, khz22, SoundRate::Khz22);
    std::ranges::copy(khz22, frames.begin());
}

void RoomChain::restart_random(std::uint32_t seed)
{
    m_slot.process->restart_random(seed);
}

bool RoomChain::is_broken() const noexcept
{
    return m_slot.process->is_broken();
}

RoomPool::RoomPool(std::shared_ptr<RoomLibrary> library) noexcept : m_library{std::move(library)} {}

std::unique_ptr<PresetChain> RoomPool::create(Engine &engine, const RoomValues &values, std::uint32_t seed)
{
    auto slot = std::ranges::find_if(m_slots, [](auto &&value) { return !value.is_used.load(); });
    if (slot == m_slots.end())
    {
        return nullptr;
    }

    // Resetting fails if it crashed.
    while (slot->process == nullptr || !slot->process->reset(values, seed))
    {
        // Values that crash the game's code don't get here, so something else must be wrong if it keeps happening. A few crashes over a long session
        // are fine.
        constexpr std::size_t          MAX_STARTS = 6;
        constexpr std::chrono::minutes QUIET_TIME{1};

        auto now = std::chrono::steady_clock::now();
        if (now - m_last_start > QUIET_TIME)
        {
            m_start_count = 0;
        }

        if (m_start_count == MAX_STARTS)
        {
            return nullptr;
        }

        ++m_start_count;
        m_last_start = now;
        auto process = m_library->start();
        if (process)
        {
            slot->process = std::move(process.value());
        }
    }

    return std::make_unique<RoomChain>(engine, *slot);
}

} // namespace source_dsp
