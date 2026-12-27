#include "change_checker.hpp"

#include "parameters.hpp"

#include <algorithm>
#include <functional>
#include <mutex>
#include <utility>

namespace source_dsp
{

ChangeChecker::ChangeChecker(std::function<void(const PresetChange &)> check) : m_check{std::move(check)}, m_thread{[this] { run(); }} {}

ChangeChecker::~ChangeChecker()
{
    {
        std::scoped_lock lock{m_mutex};
        m_is_closing = true;
    }

    m_wake.notify_one();
    m_thread.join();
}

void ChangeChecker::add(const PresetChange &change)
{
    {
        std::scoped_lock lock{m_mutex};
        auto             waiting = std::ranges::find(m_changes, change.slot, &PresetChange::slot);
        if (waiting != m_changes.end())
        {
            *waiting = change;
        }
        else
        {
            m_changes.emplace_back(change);
        }
    }

    m_wake.notify_one();
}

bool ChangeChecker::is_done()
{
    std::scoped_lock lock{m_mutex};

    return m_changes.empty() && !m_is_checking;
}

void ChangeChecker::wait()
{
    std::unique_lock lock{m_mutex};
    m_done.wait(lock, [this] { return m_changes.empty() && !m_is_checking; });
}

void ChangeChecker::run()
{
    std::unique_lock lock{m_mutex};
    while (true)
    {
        m_wake.wait(lock, [this] { return m_is_closing || !m_changes.empty(); });

        if (m_is_closing)
        {
            return;
        }

        auto change = m_changes.front();
        m_changes.erase(m_changes.begin());
        m_is_checking = true;

        lock.unlock();
        m_check(change);
        lock.lock();

        m_is_checking = false;
        m_done.notify_all();
    }
}

} // namespace source_dsp
