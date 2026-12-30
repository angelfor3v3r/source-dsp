#pragma once

#include "catalog.hpp"
#include "engine/engine.hpp"
#include "engine/preset_chain.hpp"
#include "input_history.hpp"
#include "room_chain.hpp"
#include "utility.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <semaphore>
#include <thread>

namespace source_dsp
{

class ChainBuilder;

struct ChainSettings
{
    // A slot in `Catalog`, or 0 for no chain.
    std::size_t preset{};

    PresetValues  values{};
    std::uint32_t seed = DEFAULT_SEED;

    bool operator== (const ChainSettings &) const = default;
};

enum class ChainStart : std::uint8_t
{
    // For the start of playback.
    Silence = 0,

    // The chain plays the old input first, so its tail is already there.
    OldInput,
};

// Gives a chain back to its builder instead of freeing it on the audio thread.
struct ChainReturner
{
    ChainBuilder *builder{};

    void operator() (PresetChain *chain) const noexcept;
};

using ChainPointer = std::unique_ptr<PresetChain, ChainReturner>;

// Returns how many blocks of old input `chain` can still be heard playing, so a new one like it only has to replay those. This plays a short burst
// through it to see how long that rings, so don't use `chain` after that.
std::size_t find_replay_blocks(PresetChain &chain, const EnginePreset &effects);

// Creates and frees chains on its own thread, since that allocates, runs the games' code and can start a helper program. It holds one new chain at a
// time. Only the audio thread can use this, but `Effect::prepare` can too while there's no audio.
class ChainBuilder
{
public:
    // The most old input a new chain can play, about 30 seconds. A change cuts off the echoes of anything older. Most chains don't ring that long and
    // play less.
    static constexpr std::size_t REPLAY_BLOCKS = 2584;

    // How much `InputHistory` keeps for that. The extra 4 seconds are for new input that comes in while a chain is still playing the old one.
    static constexpr std::size_t HISTORY_BLOCKS = REPLAY_BLOCKS + 344;

    // All of these have to outlive this, and every chain has to be gone before this is.
    ChainBuilder(Catalog &catalog, Engine &engine, const InputHistory &history);
    ~ChainBuilder();

    ChainBuilder(const ChainBuilder &)             = delete;
    ChainBuilder &operator= (const ChainBuilder &) = delete;

    // Returns true if `take` has a chain with these settings and this start. Otherwise, it gets created without waiting, so call this again later.
    bool prepare(const ChainSettings &settings, ChainStart start);

    // Waits until `prepare` returns true.
    void wait_for(const ChainSettings &settings, ChainStart start);

    // The settings of the chain that `take` has, or null if there isn't one yet or it doesn't have the newest input. They can be older than the last
    // ones `prepare` got.
    const ChainSettings *ready_settings() const noexcept;

    // Only call this if a chain is ready. It's null if the chain can't be created. A chain with old input also plays what came in since.
    ChainPointer take();

private:
    friend ChainReturner;

    enum class State : std::uint8_t
    {
        Empty = 0,

        // Only the thread below can use the members from `m_settings` to `m_chain`.
        Building,

        Ready,
    };

    // Only call this if a chain with old input is ready.
    bool is_current() const noexcept;

    void give_back(PresetChain *chain) noexcept;
    void run();
    void build();
    void replay_input();
    void free_returned() noexcept;

    Catalog            &m_catalog;
    Engine             &m_engine;
    const InputHistory &m_history;
    RoomPool            m_rooms;

    ChainSettings m_settings{};
    ChainStart    m_start{};

    // `InputHistory::start` when `prepare` was called. If it's different now, the chain has sound from before a stop.
    std::size_t m_history_start{};

    InputHistory::Replay         m_replay{};
    std::unique_ptr<PresetChain> m_chain{};
    std::atomic<State>           m_state{};

    // The newest one. The others follow in `PresetChain::next_returned`.
    std::atomic<PresetChain *> m_returned{};

    std::atomic<bool>         m_is_closing{};
    std::counting_semaphore<> m_work{0};
    std::thread               m_thread{};
};

} // namespace source_dsp
