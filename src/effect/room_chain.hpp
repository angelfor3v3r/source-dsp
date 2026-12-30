#pragma once

#include "engine/engine.hpp"
#include "engine/preset_chain.hpp"
#include "engine/room_process.hpp"
#include "goldsrc_helper/protocol.hpp"
#include "low_rates.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

namespace source_dsp
{

// Splits a room into its effects for the editor. Parts that the room doesn't use are left out.
EnginePreset to_effects(const RoomValues &values) noexcept;
RoomValues   to_room_values(const EnginePreset &effects);

// Plays a room and returns false if it crashes.
bool try_room(RoomProcess &process, const RoomValues &values, std::span<StereoSample> frames) noexcept;

struct RoomSlot
{
    std::unique_ptr<RoomProcess> process{};
    std::atomic<bool>            is_used{};
};

// Plays a room at the game's own sample rate, so the sound is late by `LowRates::DELAY_FRAMES`.
class RoomChain final : public PresetChain
{
public:
    // Both have to outlive this.
    RoomChain(Engine &engine, RoomSlot &slot) noexcept;
    ~RoomChain() override;

    void process(std::span<StereoSample, FRAME_COUNT> frames) override;
    void restart_random(std::uint32_t seed) override;
    bool is_broken() const noexcept override;

private:
    Engine   &m_engine;
    RoomSlot &m_slot;
    LowRates  m_rates{};
};

// The helper programs for one copy of the plugin. There are two, so a room can fade to another one.
class RoomPool
{
public:
    explicit RoomPool(std::shared_ptr<RoomLibrary> library) noexcept;

    // Starts a helper if it has to, which takes about 100 ms. Returns null if both are in use, can't start or keep crashing.
    std::unique_ptr<PresetChain> create(Engine &engine, const RoomValues &values, std::uint32_t seed);

private:
    std::shared_ptr<RoomLibrary> m_library{};
    std::array<RoomSlot, 2>      m_slots{};

    // How many helpers started without a quiet minute in between, and when the last one did.
    std::size_t                           m_start_count{};
    std::chrono::steady_clock::time_point m_last_start{};
};

} // namespace source_dsp
