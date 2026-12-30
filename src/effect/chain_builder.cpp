#include "chain_builder.hpp"

#include "block.hpp"
#include "catalog.hpp"
#include "engine/engine.hpp"
#include "engine/library.hpp"
#include "engine/preset_chain.hpp"
#include "engine/vmix.hpp"
#include "input_history.hpp"
#include "preset_values.hpp"
#include "room_chain.hpp"
#include "utility.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>

namespace source_dsp
{

namespace
{

// How many blocks `ChainBuilder::take` can play at once. A chain is further behind if nobody took it for a while, like when the preset changed again.
constexpr std::size_t MAX_LATE_BLOCKS = 16;

} // namespace

std::size_t find_replay_blocks(PresetChain &chain, const EnginePreset &effects)
{
    // Compressors and moving filters need a while to settle too, even though they don't ring.
    constexpr std::size_t MIN_BLOCKS = 172;

    // About 5 seconds. Something that rings longer than that has to replay a lot anyway, so measuring it further only adds to the wait.
    constexpr std::size_t MAX_BLOCKS = 430;

    // A gate hides what's still ringing behind it, and an oscillator never gets quiet.
    if (std::ranges::contains(effects.types, ProcessorType::MixDynamics) || std::ranges::contains(effects.types, ProcessorType::MixOscillator))
    {
        return ChainBuilder::REPLAY_BLOCKS;
    }

    // It's quiet between two echoes too, so the silence has to last longer than all the times in the preset together. The extra second is for times
    // without a knob.
    auto seconds = 1.0f;
    for (std::size_t i{}; i < effects.types.size(); ++i)
    {
        auto &values = effects.values.processors[i];
        for (auto &&knob : find_knobs(effects.types[i], values))
        {
            seconds += knob.unit == "s" ? values[knob.value] : knob.unit == "ms" ? values[knob.value] / 1000.0f : 0.0f;
        }
    }

    auto needed_blocks = (std::size_t)(seconds * (float)ENGINE_SAMPLE_RATE / (float)BLOCK_FRAMES) + 1;
    if (needed_blocks >= MAX_BLOCKS)
    {
        return ChainBuilder::REPLAY_BLOCKS;
    }

    Random      random{};
    std::size_t quiet_blocks{};
    std::size_t block_count{};
    while (quiet_blocks < needed_blocks)
    {
        if (block_count == MAX_BLOCKS)
        {
            return ChainBuilder::REPLAY_BLOCKS;
        }

        constexpr std::size_t BURST_BLOCKS = 8;
        Block                 block{};
        if (block_count < BURST_BLOCKS)
        {
            constexpr std::int32_t LOUD = 29000;
            std::ranges::generate(block, [&] { return make_noise_frame(random, LOUD); });
        }

        chain.process(block);

        // About 80 dB below the burst.
        constexpr std::int32_t QUIET = 3;

        bool is_quiet = std::ranges::all_of(block, [](auto &&sample) { return std::max(std::abs(sample.left), std::abs(sample.right)) <= QUIET; });
        quiet_blocks  = is_quiet ? quiet_blocks + 1 : 0;
        ++block_count;
    }

    return std::max(block_count - quiet_blocks, MIN_BLOCKS);
}

void ChainReturner::operator() (PresetChain *chain) const noexcept
{
    builder->give_back(chain);
}

ChainBuilder::ChainBuilder(Catalog &catalog, Engine &engine, const InputHistory &history) :
    m_catalog{catalog}, m_engine{engine}, m_history{history}, m_rooms{catalog.rooms()}, m_thread{[this] { run(); }}
{}

ChainBuilder::~ChainBuilder()
{
    m_is_closing.store(true);
    m_work.release();
    m_thread.join();
    free_returned();
}

bool ChainBuilder::prepare(const ChainSettings &settings, ChainStart start)
{
    auto state = m_state.load();
    if (state == State::Building)
    {
        return false;
    }

    if (state == State::Ready && m_settings == settings && m_start == start && (start == ChainStart::Silence || is_current()))
    {
        return true;
    }

    m_settings      = settings;
    m_start         = start;
    m_history_start = m_history.start();
    m_state.store(State::Building);
    m_work.release();

    return false;
}

void ChainBuilder::wait_for(const ChainSettings &settings, ChainStart start)
{
    while (!prepare(settings, start))
    {
        m_state.wait(State::Building);
    }
}

const ChainSettings *ChainBuilder::ready_settings() const noexcept
{
    bool is_ready = m_state.load() == State::Ready && m_start == ChainStart::OldInput && is_current();

    return is_ready ? &m_settings : nullptr;
}

ChainPointer ChainBuilder::take()
{
    replay_input();
    m_state.store(State::Empty);

    return {m_chain.release(), {.builder = this}};
}

bool ChainBuilder::is_current() const noexcept
{
    // Without a chain, nothing played the old input, so it can't be late.
    bool is_late = m_chain != nullptr && m_history.remaining(m_replay) > MAX_LATE_BLOCKS;

    return m_history_start == m_history.start() && !is_late;
}

void ChainBuilder::give_back(PresetChain *chain) noexcept
{
    chain->next_returned = m_returned.load();
    while (!m_returned.compare_exchange_weak(chain->next_returned, chain))
    {}

    m_work.release();
}

void ChainBuilder::run()
{
    while (true)
    {
        m_work.acquire();
        if (m_is_closing.load())
        {
            return;
        }

        // Check this first. Every chain that was given back before `prepare` is then sure to be freed below, and a room may need its helper.
        bool is_building = m_state.load() == State::Building;
        free_returned();
        if (is_building)
        {
            build();
            m_state.store(State::Ready);
            m_state.notify_all();
        }
    }
}

void ChainBuilder::build()
{
    auto &preset  = m_catalog[m_settings.preset];
    auto  effects = preset.effects.with(m_settings.values);
    auto  create  = [&]
    {
        // This could be a room too, so its helper has to be free first.
        m_chain = nullptr;
        if (preset.is_room)
        {
            m_chain = m_rooms.create(m_engine, to_room_values(effects), m_settings.seed);
        }
        else
        {
            m_chain = preset.mix->create(preset.graph, m_settings.values, m_settings.seed);
        }
    };

    auto create_and_replay = [&]
    {
        create();
        if (m_chain == nullptr || m_start == ChainStart::Silence)
        {
            return true;
        }

        auto block_count = find_replay_blocks(*m_chain, effects);

        // Start over, since the burst is still in that one.
        create();
        m_replay = m_history.replay(block_count);
        replay_input();

        return true;
    };

    // After a crash, there's no chain and the sound goes through.
    if (!run_guarded(create_and_replay))
    {
        m_chain = nullptr;
    }
}

void ChainBuilder::replay_input()
{
    if (m_chain == nullptr || m_start == ChainStart::Silence)
    {
        return;
    }

    // Closing the plugin would wait for all of this otherwise.
    while (!m_is_closing.load() && !m_history.is_done(m_replay))
    {
        auto block = m_history.take(m_replay);
        m_chain->process(block);
    }
}

void ChainBuilder::free_returned() noexcept
{
    auto *next = m_returned.exchange(nullptr);
    while (next != nullptr)
    {
        std::unique_ptr<PresetChain> chain{next};
        next = chain->next_returned;
    }
}

} // namespace source_dsp
