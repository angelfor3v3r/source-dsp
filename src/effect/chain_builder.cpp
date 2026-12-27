#include "chain_builder.hpp"

#include "catalog.hpp"
#include "engine/engine.hpp"
#include "engine/library.hpp"
#include "engine/preset_chain.hpp"
#include "engine/vmix.hpp"
#include "input_history.hpp"
#include "room_chain.hpp"

#include <cstddef>
#include <memory>

namespace source_dsp
{

namespace
{

// How many blocks `ChainBuilder::take` can play at once. A chain is further behind if nobody took it for a while, like when the preset changed again.
constexpr std::size_t MAX_LATE_BLOCKS = 16;

} // namespace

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
    // This could be a room too, so its helper has to be free first.
    m_chain = nullptr;

    auto &preset = m_catalog[m_settings.preset];
    if (preset.is_room)
    {
        m_chain  = m_rooms.create(m_engine, to_room_values({.types = preset.effects.types, .values = m_settings.values}), m_settings.seed);
        m_replay = m_history.replay(REPLAY_BLOCKS);
        replay_input();

        return;
    }

    auto create = [&]
    {
        m_chain  = preset.mix->create(preset.graph, m_settings.values, m_settings.seed);
        m_replay = m_history.replay(REPLAY_BLOCKS);
        replay_input();

        return true;
    };

    // After a crash, there's no chain and the sound goes through.
    if (!run_guarded(create))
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

    while (!m_history.is_done(m_replay))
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
